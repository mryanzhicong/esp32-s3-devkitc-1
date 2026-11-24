#include "network/dns_config.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr char Namespace[] = "net-dns";
constexpr char ConfigKey[] = "config";
constexpr size_t AddressCapacity = 16;
constexpr size_t RecordCapacity = 48;

char primaryDns[AddressCapacity] = {};
char secondaryDns[AddressCapacity] = {};
bool customEnabled = false;

void copyText(char *out, size_t size, const char *text) {
  if (!size) return;
  const char *source = text ? text : "";
  const size_t length = strlen(source);
  const size_t clamped = length < size - 1 ? length : size - 1;
  memcpy(out, source, clamped);
  out[clamped] = '\0';
}

bool validAddress(const char *value, bool allowEmpty) {
  if (!value || !value[0]) return allowEmpty;
  in_addr parsed{};
  return inet_pton(AF_INET, value, &parsed) == 1 && parsed.s_addr != 0;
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

bool parseRecord(const char *record, bool &enabledOut, char *primaryOut, size_t primarySize,
                 char *secondaryOut, size_t secondarySize) {
  const char *first = strchr(record, '\n');
  if (!first) return false;
  const char *second = strchr(first + 1, '\n');
  if (!second) return false;
  const size_t enabledLength = static_cast<size_t>(first - record);
  const size_t primaryLength = static_cast<size_t>(second - first - 1);
  const size_t secondaryLength = strlen(second + 1);
  if (enabledLength != 1 || (record[0] != '0' && record[0] != '1') ||
      primaryLength + 1 > primarySize || secondaryLength + 1 > secondarySize)
    return false;
  memcpy(primaryOut, first + 1, primaryLength);
  primaryOut[primaryLength] = 0;
  memcpy(secondaryOut, second + 1, secondaryLength);
  secondaryOut[secondaryLength] = 0;
  const bool enabledValue = record[0] == '1';
  if (!validAddress(primaryOut, !enabledValue) || !validAddress(secondaryOut, true)) return false;
  enabledOut = enabledValue;
  return true;
}
}  // namespace

void DnsConfig::load() {
  customEnabled = false;
  primaryDns[0] = 0;
  secondaryDns[0] = 0;
  char record[RecordCapacity] = {};
  if (!readString(ConfigKey, record, sizeof record)) return;
  bool enabledValue = false;
  char primaryValue[AddressCapacity] = {}, secondaryValue[AddressCapacity] = {};
  if (!parseRecord(record, enabledValue, primaryValue, sizeof primaryValue, secondaryValue,
                   sizeof secondaryValue))
    return;
  customEnabled = enabledValue;
  copyText(primaryDns, sizeof primaryDns, primaryValue);
  copyText(secondaryDns, sizeof secondaryDns, secondaryValue);
}

bool DnsConfig::enabled() { return customEnabled; }
const char *DnsConfig::primary() { return primaryDns; }
const char *DnsConfig::secondary() { return secondaryDns; }

bool DnsConfig::save(bool enabled, const char *primary, const char *secondary) {
  const char *nextPrimary = primary ? primary : "";
  if (!validAddress(nextPrimary, !enabled)) return false;
  if (secondary && secondary[0] && !validAddress(secondary, false)) return false;
  const char *nextSecondary = secondary && secondary[0] ? secondary : "";
  char record[RecordCapacity] = {};
  const int written =
      snprintf(record, sizeof record, "%d\n%s\n%s", enabled ? 1 : 0, nextPrimary, nextSecondary);
  if (written <= 0 || static_cast<size_t>(written) >= sizeof record) return false;
  if (!storeString(ConfigKey, record)) return false;
  customEnabled = enabled;
  copyText(primaryDns, sizeof primaryDns, nextPrimary);
  copyText(secondaryDns, sizeof secondaryDns, nextSecondary);
  return true;
}
