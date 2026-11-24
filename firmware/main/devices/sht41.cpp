#include "devices/sht41.h"
#include "diagnostics/logging.h"
#include "core/config.h"
#include "devices/i2c_bus.h"
#include "devices/sensor_calibration.h"
#include "driver/i2c_master.h"
#include "core/helpers.h"

namespace {
i2c_master_dev_handle_t sht41 = nullptr;
IndoorReading latest;
uint32_t lastRead = 0 - AppSettings::SENSOR_READ_MS;
uint32_t measurementStarted = 0;
bool measuring = false;
bool statusReported = false;
bool previousValid = false;
void reportStatus() {
  if (statusReported && previousValid == latest.valid) return;
  if (latest.valid)
    ESP_LOGI(LogTags::Sensor, "Reading available: %.1f C, %.1f %%RH", latest.temperature, latest.humidity);
  else
    ESP_LOGW(LogTags::Sensor, "Reading unavailable; check J6/J7 3V3/GND/SCL/SDA");
  previousValid = latest.valid;
  statusReported = true;
}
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
  if (sht41) return;
  if (!I2cBus::begin()) return;
  i2c_device_config_t dev{};
  dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dev.device_address = 0x44;
  dev.scl_speed_hz = 100000;
  if (i2c_master_bus_add_device(I2cBus::handle(), &dev, &sht41) != ESP_OK)
    sht41 = nullptr;
}
void Sensors::update(uint32_t now) {
  if (!measuring) {
    if (now - lastRead < AppSettings::SENSOR_READ_MS) return;
    lastRead = now;
    if (!sht41) begin();
    const uint8_t command = 0xfd;
    if (!sht41 || i2c_master_transmit(sht41, &command, 1, 100) != ESP_OK) {
      latest.valid = latest.connected = false;
      reportStatus();
      return;
    }
    measurementStarted = uptime_ms();
    measuring = true;
    return;
  }
  if (now - measurementStarted < 12) return;
  measuring = false;
  latest.valid = latest.connected = false;
  uint8_t data[6];
  if (i2c_master_receive(sht41, data, sizeof data, 100) != ESP_OK) { reportStatus(); return; }
  if (crc8(data) != data[2] || crc8(data + 3) != data[5]) { reportStatus(); return; }
  const uint16_t t = (uint16_t(data[0]) << 8) | data[1];
  const uint16_t h = (uint16_t(data[3]) << 8) | data[4];
  const float rawTemperature = -45.0f + 175.0f * t / 65535.0f;
  const float rawHumidity = clamp_value(-6.0f + 125.0f * h / 65535.0f, 0.0f, 100.0f);
  latest.temperature =
      rawTemperature + SensorCalibration::temperatureTenths() / 10.0f;
  latest.humidity = clamp_value(
      rawHumidity + SensorCalibration::humidityTenths() / 10.0f, 0.0f, 100.0f);
  latest.connected = latest.valid = true;
  reportStatus();
}
IndoorReading Sensors::reading() { return latest; }
