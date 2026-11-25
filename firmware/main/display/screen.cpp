#include "diagnostics/logging.h"
#include "display/screen.h"
#include "display/tft_fonts.h"
#include "display/theme.h"
#include "board/board_config.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <algorithm>
#include <optional>
namespace {
constexpr int kDmaRows = 40;
esp_lcd_panel_io_handle_t io = nullptr;
esp_lcd_panel_handle_t panel = nullptr;
bool busReady = false;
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

void showFontNotice(lv_display_t *display) {
  auto *screen = lv_display_get_screen_active(display);
  lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(screen, lv_color_hex(UiTheme::Dark.background), 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

  auto *message = lv_label_create(screen);
  lv_obj_set_width(message, lv_pct(90));
  lv_obj_set_style_text_font(message, LV_FONT_DEFAULT, 0);
  lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(message, lv_color_hex(UiTheme::Dark.warning), 0);
  lv_obj_set_style_text_line_space(message, 5, 0);
  lv_label_set_text(message, "TFT font unavailable\n\nFlash the font partition\nand restart the device.");
  lv_obj_center(message);
}

bool startTftUi() {
  lvgl_port_cfg_t portConfig = ESP_LVGL_PORT_INIT_CONFIG();
  // FreeType's gray rasterizer can allocate a 16 KiB buffer on the caller's stack.
  portConfig.task_stack = 28 * 1024;
  portConfig.task_stack_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  if (lvgl_port_init(&portConfig) != ESP_OK) return false;
  if (lvgl_port_lock(0)) {
    const bool fontsLoaded = TftFonts::load(uiFonts);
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
    if (!uiDisplay) {
      if (fontsLoaded) TftFonts::release(uiFonts);
    } else if (fontsLoaded) {
      ui.emplace(uiFonts);
    } else {
      ESP_LOGW(LogTags::Display, "TFT font unavailable; flash the font partition and restart");
      showFontNotice(uiDisplay);
    }
    lvgl_port_unlock();
  }
  if (!uiDisplay) lvgl_port_deinit();
  return uiDisplay != nullptr;
}
}

bool DisplayDriver::begin() {
  if (initialized) return true;
  const auto failed = []() {
    ledc_stop(kBacklightSpeed, kBacklightChannel, 0);
    if (panel) { esp_lcd_panel_del(panel); panel = nullptr; }
    if (io) { esp_lcd_panel_io_del(io); io = nullptr; }
    if (busReady) { spi_bus_free(SPI2_HOST); busReady = false; }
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
  if (!startTftUi()) {
    ESP_LOGE(LogTags::Display, "LVGL initialization failed");
    return failed();
  }
  initialized = true;
  setAwake(true);
  if (ui) {
    ESP_LOGI(LogTags::Display, "LVGL RGB565: %lu Hz, two %u-byte DMA buffers",
             static_cast<unsigned long>(AppSettings::DISPLAY_SPI_HZ),
             static_cast<unsigned>(AppSettings::DISPLAY_WIDTH * kDmaRows * sizeof(uint16_t)));
  }
  return true;
}

bool DisplayDriver::ready() { return initialized; }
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
  if (!lvgl_port_lock(100)) return false;
  const bool applied = setPanelRotation(rotated180) == ESP_OK;
  if (applied) {
    rotated = rotated180;
    lv_obj_invalidate(lv_display_get_screen_active(uiDisplay));
  }
  lvgl_port_unlock();
  return applied;
}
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
