#pragma once
#include "driver/i2c_master.h"

// J6/J7 I2C bus shared by the SHT41 (0x44) and DS3231 RTC (0x68).
namespace I2cBus {
bool begin();
i2c_master_bus_handle_t handle();
}
