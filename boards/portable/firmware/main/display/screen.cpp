#include "diagnostics/logging.h"
#include "display/screen.h"
#include "board/board_config.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <algorithm>
#include <stdio.h>
// ---------- TFT 驱动与整屏画布 ----------
namespace {
constexpr int kStripRows = 16;
GFXcanvas16 frame(AppSettings::DISPLAY_WIDTH, AppSettings::DISPLAY_HEIGHT);
esp_lcd_panel_handle_t panel = nullptr;
esp_lcd_panel_io_handle_t io = nullptr;
bool busReady = false;
bool faulted = false;
SemaphoreHandle_t transferDone = nullptr;
uint16_t *strip = nullptr;
bool initialized = false;
bool rotated = false;
bool IRAM_ATTR onColorDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t *, void *ctx) {
  BaseType_t wake = pdFALSE;
  xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(ctx), &wake);
  return wake == pdTRUE;
}
}

bool DisplayDriver::begin() {
  if (initialized) return !faulted;
  const auto failed = []() {
    if (panel) { esp_lcd_panel_del(panel); panel = nullptr; }
    if (io) { esp_lcd_panel_io_del(io); io = nullptr; }
    if (busReady) { spi_bus_free(SPI2_HOST); busReady = false; }
    heap_caps_free(strip); strip = nullptr;
    if (transferDone) { vSemaphoreDelete(transferDone); transferDone = nullptr; }
    frame.release();
    return false;
  };
  const auto backlight = static_cast<gpio_num_t>(BoardPins::TFT_BACKLIGHT);
  gpio_set_level(backlight, 0);
  if (gpio_set_direction(backlight, GPIO_MODE_OUTPUT) != ESP_OK) return false;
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
  if (esp_lcd_new_panel_io_spi(SPI2_HOST, &ioConfig, &io) != ESP_OK) return failed();
  esp_lcd_panel_dev_config_t dev{};
  dev.reset_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_RESET);
  dev.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  dev.data_endian = LCD_RGB_DATA_ENDIAN_LITTLE;
  dev.bits_per_pixel = 16;
  if (esp_lcd_new_panel_st7789(io, &dev, &panel) != ESP_OK) return failed();
  if (esp_lcd_panel_reset(panel) != ESP_OK || esp_lcd_panel_init(panel) != ESP_OK) return failed();
  // Match the previous physical panel orientation and inversion.
  if (esp_lcd_panel_swap_xy(panel, true) != ESP_OK ||
      esp_lcd_panel_set_gap(panel, AppSettings::DISPLAY_X_GAP, AppSettings::DISPLAY_Y_GAP) != ESP_OK ||
      esp_lcd_panel_mirror(panel, true, true) != ESP_OK ||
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
  gpio_set_level(static_cast<gpio_num_t>(BoardPins::TFT_BACKLIGHT), awake && ready());
}
bool DisplayDriver::setRotation(bool rotated180) {
  if (!ready()) return false;
  if (rotated == rotated180) return true;
  // Both axes are mirrored in the default upright orientation. Switching
  // both mirrors rotates the panel 180 degrees without changing canvas size.
  if (esp_lcd_panel_mirror(panel, !rotated180, !rotated180) != ESP_OK)
    return false;
  if (esp_lcd_panel_set_gap(panel, AppSettings::DISPLAY_X_GAP,
                            AppSettings::DISPLAY_Y_GAP + (rotated180 ? 1 : 0)) != ESP_OK) return false;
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
      strip[i] = source[i];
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
