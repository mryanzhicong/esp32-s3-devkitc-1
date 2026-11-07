#include "devices/i2c_bus.h"
#include "board/board_config.h"
#include "diagnostics/logging.h"

namespace {
i2c_master_bus_handle_t bus = nullptr;
bool failureReported = false;
}

bool I2cBus::begin() {
  if (bus) return true;
  i2c_master_bus_config_t cfg{};
  cfg.i2c_port = I2C_NUM_0;
  cfg.sda_io_num = static_cast<gpio_num_t>(BoardPins::I2C_DATA);
  cfg.scl_io_num = static_cast<gpio_num_t>(BoardPins::I2C_CLOCK);
  cfg.clk_source = I2C_CLK_SRC_DEFAULT;
  cfg.glitch_ignore_cnt = 7;
  cfg.flags.enable_internal_pullup = true;
  if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) {
    bus = nullptr;
    if (!failureReported) {
      ESP_LOGW(LogTags::Sensor, "I2C bus initialization failed");
      failureReported = true;
    }
    return false;
  }
  return true;
}

i2c_master_bus_handle_t I2cBus::handle() { return bus; }
