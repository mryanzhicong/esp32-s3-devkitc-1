#pragma once
#include <stdint.h>

// Runtime temperature/humidity compensation. Values are stored in tenths of a
// degree / percent so 0.1 resolution survives without floats in NVS.
namespace SensorCalibration {
constexpr int16_t TEMPERATURE_MIN = -100;  // -10.0 C
constexpr int16_t TEMPERATURE_MAX = 100;   // +10.0 C
constexpr int16_t HUMIDITY_MIN = -200;     // -20.0 %
constexpr int16_t HUMIDITY_MAX = 200;      // +20.0 %

// Loads the saved values (or the built-in defaults). Call after NVS init and
// before the first sensor read.
void load();
int16_t temperatureTenths();
int16_t humidityTenths();
bool save(int16_t temperatureTenths, int16_t humidityTenths);
}
