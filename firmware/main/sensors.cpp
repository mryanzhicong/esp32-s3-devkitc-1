#include "sensors.h"
#include "project_config.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>

namespace {
i2c_master_bus_handle_t bus = nullptr;
i2c_master_dev_handle_t sht41 = nullptr;
IndoorReading latest;
uint32_t lastRead = 0;
uint8_t crc8(const uint8_t *bytes) {
  uint8_t crc = 0xff;
  for (int i = 0; i < 2; ++i) {
    crc ^= bytes[i];
    for (int bit = 0; bit < 8; ++bit) crc = crc & 0x80 ? (crc << 1) ^ 0x31 : crc << 1;
  }
  return crc;
}
}
void Sensors::begin() {
  i2c_master_bus_config_t cfg{};
  cfg.i2c_port = I2C_NUM_0;
  cfg.sda_io_num = static_cast<gpio_num_t>(BoardPins::SHT41_DATA);
  cfg.scl_io_num = static_cast<gpio_num_t>(BoardPins::SHT41_CLOCK);
  cfg.clk_source = I2C_CLK_SRC_DEFAULT;
  cfg.glitch_ignore_cnt = 7;
  cfg.flags.enable_internal_pullup = true;
  if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) return;
  i2c_device_config_t dev{};
  dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dev.device_address = 0x44;
  dev.scl_speed_hz = 100000;
  if (i2c_master_bus_add_device(bus, &dev, &sht41) != ESP_OK) sht41 = nullptr;
  lastRead = 0 - AppSettings::SENSOR_READ_MS;
}
void Sensors::update(uint32_t now) {
  if (now - lastRead < AppSettings::SENSOR_READ_MS) return;
  lastRead = now;
  latest.valid = latest.connected = false;
  if (!sht41) return;
  const uint8_t command = 0xfd;
  if (i2c_master_transmit(sht41, &command, 1, 100) != ESP_OK) return;
  vTaskDelay(pdMS_TO_TICKS(12));
  uint8_t data[6];
  if (i2c_master_receive(sht41, data, sizeof data, 100) != ESP_OK) return;
  if (crc8(data) != data[2] || crc8(data + 3) != data[5]) return;
  const uint16_t t = (uint16_t(data[0]) << 8) | data[1];
  const uint16_t h = (uint16_t(data[3]) << 8) | data[4];
  latest.temperature = -45.0f + 175.0f * t / 65535.0f;
  latest.humidity = fmaxf(0.0f, fminf(100.0f, -6.0f + 125.0f * h / 65535.0f));
  latest.connected = latest.valid = true;
}
IndoorReading Sensors::reading() { return latest; }
