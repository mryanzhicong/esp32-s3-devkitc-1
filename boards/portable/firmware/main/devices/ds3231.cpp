#include "devices/ds3231.h"
#include "core/time_limits.h"
#include "devices/i2c_bus.h"
#include "diagnostics/logging.h"
#include "driver/i2c_master.h"
#include <stddef.h>
#include <sys/time.h>
#include <time.h>

namespace {
constexpr uint8_t kAddress = 0x68;
constexpr uint8_t kTimeRegister = 0x00;
constexpr uint8_t kStatusRegister = 0x0f;
constexpr uint8_t kOscillatorStopped = 0x80;
constexpr uint8_t kStatusWritable = 0xd8;
constexpr int kTimeoutMs = 100;

i2c_master_dev_handle_t device = nullptr;
bool probeReported = false;
bool oscillatorStopped = false;
bool validTime = false;

bool readRegisters(uint8_t reg, uint8_t *data, size_t size) {
  if (!device) return false;
  return i2c_master_transmit_receive(device, &reg, 1, data, size, kTimeoutMs) == ESP_OK;
}

bool writeRegister(uint8_t reg, uint8_t value) {
  if (!device) return false;
  const uint8_t data[] = {reg, value};
  return i2c_master_transmit(device, data, sizeof data, kTimeoutMs) == ESP_OK;
}

bool readTime(time_t &utc) {
  validTime = false;
  uint8_t status = 0;
  if (!readRegisters(kStatusRegister, &status, 1)) {
    ESP_LOGW(LogTags::Clock, "DS3231 status read failed");
    return false;
  }
  oscillatorStopped = (status & kOscillatorStopped) != 0;
  if (oscillatorStopped) {
    ESP_LOGW(LogTags::Clock, "DS3231 oscillator stopped; time not adopted");
    return false;
  }

  uint8_t data[7] = {};
  if (!readRegisters(kTimeRegister, data, sizeof data)) {
    ESP_LOGW(LogTags::Clock, "DS3231 time read failed");
    return false;
  }

  uint8_t second = 0, minute = 0, hour = 0, day = 0, month = 0, year = 0;
  if (!Ds3231::fromBcd(static_cast<uint8_t>(data[0] & 0x7f), second) ||
      !Ds3231::fromBcd(static_cast<uint8_t>(data[1] & 0x7f), minute)) {
    ESP_LOGW(LogTags::Clock, "DS3231 invalid time registers");
    return false;
  }
  if (data[2] & 0x40) {
    uint8_t hour12 = 0;
    if (!Ds3231::fromBcd(static_cast<uint8_t>(data[2] & 0x1f), hour12) ||
        hour12 < 1 || hour12 > 12) {
      ESP_LOGW(LogTags::Clock, "DS3231 invalid 12-hour register");
      return false;
    }
    hour = static_cast<uint8_t>((hour12 % 12) + ((data[2] & 0x20) ? 12 : 0));
  } else if (!Ds3231::fromBcd(static_cast<uint8_t>(data[2] & 0x3f), hour)) {
    ESP_LOGW(LogTags::Clock, "DS3231 invalid hour register");
    return false;
  }
  if (!Ds3231::fromBcd(static_cast<uint8_t>(data[4] & 0x3f), day) ||
      !Ds3231::fromBcd(static_cast<uint8_t>(data[5] & 0x1f), month) ||
      !Ds3231::fromBcd(data[6], year)) {
    ESP_LOGW(LogTags::Clock, "DS3231 invalid date registers");
    return false;
  }
  const int fullYear = 2000 + year + ((data[5] & 0x80) ? 100 : 0);
  if (!Ds3231::validDateTime(fullYear, month, day, hour, minute, second)) {
    ESP_LOGW(LogTags::Clock, "DS3231 date out of range");
    return false;
  }

  struct tm local{};
  local.tm_year = fullYear - 1900;
  local.tm_mon = month - 1;
  local.tm_mday = day;
  local.tm_hour = hour;
  local.tm_min = minute;
  local.tm_sec = second;
  local.tm_isdst = 0;
  const time_t value = mktime(&local);
  if (value == static_cast<time_t>(-1)) {
    ESP_LOGW(LogTags::Clock, "DS3231 local time conversion failed");
    return false;
  }
  utc = value;
  validTime = true;
  return true;
}
}

bool Ds3231::begin() {
  if (device) return true;
  if (!I2cBus::begin(true)) return false;
  if (i2c_master_probe(I2cBus::handle(true), kAddress, kTimeoutMs) != ESP_OK) {
    if (!probeReported) {
      ESP_LOGW(LogTags::Clock, "DS3231 not found at 0x68");
      probeReported = true;
    }
    return false;
  }
  i2c_device_config_t cfg{};
  cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  cfg.device_address = kAddress;
  cfg.scl_speed_hz = 100000;
  if (i2c_master_bus_add_device(I2cBus::handle(true), &cfg, &device) != ESP_OK) {
    device = nullptr;
    ESP_LOGW(LogTags::Clock, "DS3231 device registration failed");
    return false;
  }
  return true;
}

bool Ds3231::present() { return device != nullptr; }
bool Ds3231::stopped() { return oscillatorStopped; }
bool Ds3231::timeValid() { return validTime; }

bool Ds3231::read(time_t &utc) {
  if (!device) return false;
  return readTime(utc);
}

bool Ds3231::restoreSystemClock() {
  if (!begin()) return false;
  time_t value = 0;
  if (!readTime(value)) return false;
  if (value <= kEarliestValidTime) {
    ESP_LOGW(LogTags::Clock, "DS3231 time is not plausible; waiting for NTP");
    return false;
  }
  timeval tv{};
  tv.tv_sec = value;
  tv.tv_usec = 0;
  if (settimeofday(&tv, nullptr) != 0) {
    ESP_LOGE(LogTags::Clock, "Could not apply DS3231 time");
    return false;
  }
  struct tm local{};
  char text[20] = {};
  if (localtime_r(&value, &local) &&
      strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &local)) {
    ESP_LOGI(LogTags::Clock, "System clock restored from DS3231: %s", text);
  } else {
    ESP_LOGI(LogTags::Clock, "System clock restored from DS3231");
  }
  return true;
}

bool Ds3231::write(time_t utc) {
  if (!begin()) return false;
  if (utc <= kEarliestValidTime) return false;
  struct tm local{};
  if (!localtime_r(&utc, &local)) return false;
  const int year = local.tm_year + 1900;
  if (!validDateTime(year, local.tm_mon + 1, local.tm_mday, local.tm_hour,
                     local.tm_min, local.tm_sec)) {
    ESP_LOGW(LogTags::Clock, "DS3231 write skipped: date out of range");
    return false;
  }

  uint8_t data[8] = {};
  data[0] = kTimeRegister;
  data[1] = toBcd(static_cast<uint8_t>(local.tm_sec));
  data[2] = toBcd(static_cast<uint8_t>(local.tm_min));
  data[3] = toBcd(static_cast<uint8_t>(local.tm_hour));  // Force 24-hour mode.
  data[4] = static_cast<uint8_t>(local.tm_wday + 1);     // Sunday=1 .. Saturday=7.
  data[5] = toBcd(static_cast<uint8_t>(local.tm_mday));
  data[6] = toBcd(static_cast<uint8_t>(local.tm_mon + 1));
  if (year >= 2100) data[6] |= 0x80;
  data[7] = toBcd(static_cast<uint8_t>(year % 100));
  if (i2c_master_transmit(device, data, sizeof data, kTimeoutMs) != ESP_OK) {
    ESP_LOGW(LogTags::Clock, "DS3231 time write failed");
    return false;
  }
  validTime = true;

  uint8_t status = 0;
  if (!readRegisters(kStatusRegister, &status, 1)) {
    ESP_LOGW(LogTags::Clock, "DS3231 status read failed after write");
    return false;
  }
  oscillatorStopped = (status & kOscillatorStopped) != 0;
  if (oscillatorStopped &&
      !writeRegister(kStatusRegister,
                     static_cast<uint8_t>((status & kStatusWritable) &
                                          ~kOscillatorStopped))) {
    ESP_LOGW(LogTags::Clock, "DS3231 OSF clear failed");
    return false;
  }
  oscillatorStopped = false;
  return true;
}
