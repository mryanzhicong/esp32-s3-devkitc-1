#include "devices/sensor_calibration.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr char Namespace[] = "sensor-cal";
constexpr char ConfigKey[] = "config";
constexpr int16_t DefaultTemperatureTenths = 0;
constexpr int16_t DefaultHumidityTenths = 0;

int16_t currentTemperature = DefaultTemperatureTenths;
int16_t currentHumidity = DefaultHumidityTenths;

bool valid(int16_t temperature, int16_t humidity) {
  return temperature >= SensorCalibration::TEMPERATURE_MIN &&
         temperature <= SensorCalibration::TEMPERATURE_MAX &&
         humidity >= SensorCalibration::HUMIDITY_MIN &&
         humidity <= SensorCalibration::HUMIDITY_MAX;
}

bool readString(const char *key, char *out, size_t size) {
  nvs_handle_t handle;
  if (nvs_open(Namespace, NVS_READONLY, &handle) != ESP_OK) return false;
  size_t length = size;
  const esp_err_t err = nvs_get_str(handle, key, out, &length);
  nvs_close(handle);
  return err == ESP_OK && out[0] != 0;
}

bool storeString(const char *key, const char *value) {
  nvs_handle_t handle;
  if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK) return false;
  const esp_err_t written = nvs_set_str(handle, key, value);
  const esp_err_t committed = written == ESP_OK ? nvs_commit(handle) : written;
  nvs_close(handle);
  return written == ESP_OK && committed == ESP_OK;
}
}  // namespace

void SensorCalibration::load() {
  currentTemperature = DefaultTemperatureTenths;
  currentHumidity = DefaultHumidityTenths;
  char record[24] = {};
  if (!readString(ConfigKey, record, sizeof record)) return;
  int temperature = 0, humidity = 0;
  if (sscanf(record, "%d\n%d", &temperature, &humidity) != 2) return;
  if (!valid(static_cast<int16_t>(temperature), static_cast<int16_t>(humidity))) return;
  currentTemperature = static_cast<int16_t>(temperature);
  currentHumidity = static_cast<int16_t>(humidity);
}

int16_t SensorCalibration::temperatureTenths() { return currentTemperature; }
int16_t SensorCalibration::humidityTenths() { return currentHumidity; }

bool SensorCalibration::save(int16_t temperature, int16_t humidity) {
  if (!valid(temperature, humidity)) return false;
  char record[24] = {};
  const int written = snprintf(record, sizeof record, "%d\n%d", temperature, humidity);
  if (written <= 0 || static_cast<size_t>(written) >= sizeof record) return false;
  if (!storeString(ConfigKey, record)) return false;
  currentTemperature = temperature;
  currentHumidity = humidity;
  return true;
}
