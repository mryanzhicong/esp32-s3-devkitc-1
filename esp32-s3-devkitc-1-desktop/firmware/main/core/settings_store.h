#pragma once
#include "nvs.h"
#include <stddef.h>
#include <stdint.h>

// Small native ESP-IDF NVS facade for the existing settings keys.
class SettingsStore {
 public:
  SettingsStore() = default;
  ~SettingsStore() { end(); }
  SettingsStore(const SettingsStore &) = delete;
  SettingsStore &operator=(const SettingsStore &) = delete;
  bool begin(const char *name, bool readOnly) {
    end();
    readOnly_ = readOnly;
    return nvs_open(name, readOnly ? NVS_READONLY : NVS_READWRITE, &handle_) == ESP_OK;
  }
  void end() { if (handle_) { nvs_close(handle_); handle_ = 0; } }
  uint8_t getUChar(const char *key, uint8_t fallback) const {
    uint8_t value=fallback;
    return handle_ && nvs_get_u8(handle_,key,&value)==ESP_OK ? value : fallback;
  }
  bool getBool(const char *key, bool fallback) const { return getUChar(key,fallback?1:0)!=0; }
  size_t putUChar(const char *key, uint8_t value) {
    return handle_ && !readOnly_ && nvs_set_u8(handle_,key,value)==ESP_OK &&
           nvs_commit(handle_)==ESP_OK ? 1 : 0;
  }
  size_t putBool(const char *key, bool value) { return putUChar(key,value?1:0); }
 private:
  nvs_handle_t handle_=0;
  bool readOnly_=true;
};
