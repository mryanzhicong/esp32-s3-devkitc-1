#include "diagnostics/logging.h"
#include "display/screen.h"
#include "display/tft_fonts.h"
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
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <algorithm>
#include <stdio.h>
#include <optional>
// ---------- TFT 驱动与整屏画布 ----------
namespace {
constexpr int kStripRows = 16;
constexpr int kDmaRows = 40;
GFXcanvas16 frame(AppSettings::DISPLAY_WIDTH, AppSettings::DISPLAY_HEIGHT);
esp_lcd_panel_io_handle_t io = nullptr;
esp_lcd_panel_handle_t panel = nullptr;
bool busReady = false;
bool faulted = false;
SemaphoreHandle_t transferDone = nullptr;
uint16_t *strip = nullptr;
bool initialized = false;
bool rotated = false;
bool dimmed = false;
TftUi::Fonts uiFonts{};
std::optional<TftUi::View> ui;
lv_display_t *uiDisplay = nullptr;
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

bool startTftUi() {
  if (!TftFonts::available()) return false;
  lvgl_port_cfg_t portConfig = ESP_LVGL_PORT_INIT_CONFIG();
  // FreeType's gray rasterizer can allocate a 16 KiB buffer on the caller's stack.
  portConfig.task_stack = 20000;
  portConfig.task_stack_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  if (lvgl_port_init(&portConfig) != ESP_OK) return false;
  if (lvgl_port_lock(0)) {
    if (TftFonts::load(uiFonts)) {
      lvgl_port_display_cfg_t config{};
      config.io_handle = io;
      config.panel_handle = panel;
      config.buffer_size = AppSettings::DISPLAY_WIDTH * kDmaRows;
      config.double_buffer = true;
      config.hres = AppSettings::DISPLAY_WIDTH;
      config.vres = AppSettings::DISPLAY_HEIGHT;
      config.rotation.mirror_x = !rotated;
      config.rotation.mirror_y = !rotated;
      config.color_format = LV_COLOR_FORMAT_RGB565;
      config.flags.buff_dma = true;
      config.flags.swap_bytes = true;
      uiDisplay = lvgl_port_add_disp(&config);
      if (uiDisplay) {
        ui.emplace(uiFonts);
        TftFonts::warmClock(uiFonts.time);
      } else {
        TftFonts::release(uiFonts);
      }
    }
    lvgl_port_unlock();
  }
  if (!ui) lvgl_port_deinit();
  return ui.has_value();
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
  spi_bus_config_t bus{};
  bus.mosi_io_num = BoardPins::TFT_DATA;
  bus.miso_io_num = -1;
  bus.sclk_io_num = BoardPins::TFT_CLOCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = AppSettings::DISPLAY_WIDTH * kDmaRows * sizeof(uint16_t) + 8;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return failed();
  busReady = true;
  esp_lcd_panel_io_spi_config_t ioConfig{};
  ioConfig.cs_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_CS);
  ioConfig.dc_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_DC);
  ioConfig.spi_mode = 0;
  ioConfig.pclk_hz = AppSettings::DISPLAY_SPI_HZ;
  ioConfig.trans_queue_depth = 2;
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
  if (startTftUi()) {
    initialized = true;
    setAwake(true);
    ESP_LOGI(LogTags::Display, "LVGL RGB565: %lu Hz, two %u-byte DMA buffers",
             static_cast<unsigned long>(AppSettings::DISPLAY_SPI_HZ),
             static_cast<unsigned>(AppSettings::DISPLAY_WIDTH * kDmaRows * sizeof(uint16_t)));
    return true;
  }
  ESP_LOGW(LogTags::Display, "LVGL or TFT font unavailable; using ASCII display");
  transferDone = xSemaphoreCreateBinary();
  strip = static_cast<uint16_t *>(heap_caps_malloc(
      AppSettings::DISPLAY_WIDTH * kStripRows * sizeof(uint16_t),
      MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  esp_lcd_panel_io_callbacks_t callbacks{};
  callbacks.on_color_trans_done = onColorDone;
  if (!transferDone || !strip || !frame.allocate() ||
      esp_lcd_panel_io_register_event_callbacks(io, &callbacks, transferDone) != ESP_OK) return failed();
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
  const uint32_t brightness = dimmed ? std::min<uint8_t>(screenBrightness, 20) : screenBrightness;
  const uint32_t duty = backlightOn
      ? (brightness * 255 + 50) / 100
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
void DisplayDriver::setDimmed(bool value) {
  if (dimmed == value) return;
  dimmed = value;
  if (ready()) setAwake(backlightOn);
}
bool DisplayDriver::setRotation(bool rotated180) {
  if (!ready()) return false;
  if (rotated == rotated180) return true;
  if (ui && !lvgl_port_lock(100)) return false;
  const bool applied = setPanelRotation(rotated180) == ESP_OK;
  if (applied) rotated = rotated180;
  if (ui) {
    if (applied) lv_obj_invalidate(lv_display_get_screen_active(uiDisplay));
    lvgl_port_unlock();
  }
  return applied;
}
GFXcanvas16 &DisplayDriver::canvas() { return frame; }
bool DisplayDriver::hasTftUi() { return ui.has_value(); }
void DisplayDriver::logStackWatermarks() {
  if (!ui) return;
  const auto task = xTaskGetHandle("taskLVGL");
  if (!task) return;
  ESP_LOGI(LogTags::Display, "Stack low watermark (bytes): main=%u, LVGL=%u",
           static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
           static_cast<unsigned>(uxTaskGetStackHighWaterMark(task)));
}
TftUi::View *DisplayDriver::lockTftUi() {
  return ui && lvgl_port_lock(20) ? &*ui : nullptr;
}
void DisplayDriver::unlockTftUi() { lvgl_port_unlock(); }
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
