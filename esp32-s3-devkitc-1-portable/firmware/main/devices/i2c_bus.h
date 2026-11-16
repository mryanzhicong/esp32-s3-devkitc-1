#pragma once
#include "driver/i2c_master.h"

// Separate buses: I2C0 for SHT41 (0x44), I2C1 for DS3231 (0x68).
namespace I2cBus {
bool begin(bool rtc = false);
i2c_master_bus_handle_t handle(bool rtc = false);
}
