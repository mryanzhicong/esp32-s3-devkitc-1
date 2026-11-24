#include "voice/gateway_config.h"
#include "nvs.h"
#include <string.h>

namespace {
constexpr char Namespace[] = "voice";
constexpr char HttpKey[] = "http";
constexpr char WsKey[] = "ws";
constexpr char TokenKey[] = "token";
constexpr char ConfigKey[] = "config";
constexpr size_t UrlCapacity = 256;   // matches the VoiceWs uri buffer
constexpr size_t TokenCapacity = 257; // 256 bytes + NUL

char http[UrlCapacity] = {};
char ws[UrlCapacity] = {};
char tokenValue[TokenCapacity] = {};

void copyText(char *out, size_t size, const char *text) {
  if (!size) return;
  const char *source = text ? text : "";
  const size_t length = strlen(source);
  const size_t clamped = length < size - 1 ? length : size - 1;
  memcpy(out, source, clamped);
  out[clamped] = '\0';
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

const char *keptToken(const char *incoming) {
  return incoming && incoming[0] ? incoming : tokenValue;
}


bool parseRecord(const char *record, char *httpOut, size_t httpSize, char *wsOut, size_t wsSize,
                 char *tokenOut, size_t tokenSize) {
  const char *first = record ? strchr(record, '\n') : nullptr;
  if (!first) return false;
  const char *second = strchr(first + 1, '\n');
  if (!second) return false;
  const size_t httpLength = static_cast<size_t>(first - record);
  const size_t wsLength = static_cast<size_t>(second - first - 1);
  const size_t tokenLength = strlen(second + 1);
  if (httpLength + 1 > httpSize || wsLength + 1 > wsSize || tokenLength + 1 > tokenSize)
    return false;
  memcpy(httpOut, record, httpLength);
  httpOut[httpLength] = 0;
  memcpy(wsOut, first + 1, wsLength);
  wsOut[wsLength] = 0;
  memcpy(tokenOut, second + 1, tokenLength);
  tokenOut[tokenLength] = 0;
  return true;
}

bool readRecord(char *httpOut, size_t httpSize, char *wsOut, size_t wsSize, char *tokenOut,
                size_t tokenSize) {
  char record[UrlCapacity * 2 + TokenCapacity + 2] = {};
  return readString(ConfigKey, record, sizeof record) &&
         parseRecord(record, httpOut, httpSize, wsOut, wsSize, tokenOut, tokenSize);
}
}  // namespace

void GatewayConfig::load() {
  memset(http, 0, sizeof http);
  memset(ws, 0, sizeof ws);
  memset(tokenValue, 0, sizeof tokenValue);
  char storedHttp[UrlCapacity] = {}, storedWs[UrlCapacity] = {}, storedToken[TokenCapacity] = {};
  if (readRecord(storedHttp, sizeof storedHttp, storedWs, sizeof storedWs, storedToken,
                 sizeof storedToken)) {
    copyText(http, sizeof http, storedHttp);
    copyText(ws, sizeof ws, storedWs);
    copyText(tokenValue, sizeof tokenValue, storedToken);
    return;
  }
  // Backward compatibility: earlier firmware stored the three values separately.
  readString(HttpKey, http, sizeof http);
  readString(WsKey, ws, sizeof ws);
  readString(TokenKey, tokenValue, sizeof tokenValue);
}

const char *GatewayConfig::httpUrl() { return http; }
const char *GatewayConfig::wsUrl() { return ws; }
const char *GatewayConfig::token() { return tokenValue; }
bool GatewayConfig::tokenSet() { return tokenValue[0] != 0; }

bool GatewayConfig::persist(const char *newHttp, const char *newWs, const char *newToken) {
  const char *storedToken = keptToken(newToken);
  // One NVS record keeps the three values consistent if a write fails.
  char record[UrlCapacity * 2 + TokenCapacity + 2] = {};
  const int written = snprintf(record, sizeof record, "%s\n%s\n%s", newHttp ? newHttp : "",
                               newWs ? newWs : "", storedToken);
  return written > 0 && static_cast<size_t>(written) < sizeof record &&
         storeString(ConfigKey, record);
}

void GatewayConfig::apply(const char *newHttp, const char *newWs, const char *newToken) {
  copyText(http, sizeof http, newHttp);
  copyText(ws, sizeof ws, newWs);
  copyText(tokenValue, sizeof tokenValue, keptToken(newToken));
}

bool GatewayConfig::clear() {
  nvs_handle_t handle;
  if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK) return false;
  const esp_err_t configErased = nvs_erase_key(handle, ConfigKey);
  const esp_err_t httpErased = nvs_erase_key(handle, HttpKey);
  const esp_err_t wsErased = nvs_erase_key(handle, WsKey);
  const esp_err_t tokenErased = nvs_erase_key(handle, TokenKey);
  const bool erased = (configErased == ESP_OK || configErased == ESP_ERR_NVS_NOT_FOUND) &&
                      (httpErased == ESP_OK || httpErased == ESP_ERR_NVS_NOT_FOUND) &&
                      (wsErased == ESP_OK || wsErased == ESP_ERR_NVS_NOT_FOUND) &&
                      (tokenErased == ESP_OK || tokenErased == ESP_ERR_NVS_NOT_FOUND);
  const esp_err_t committed = erased ? nvs_commit(handle) : ESP_FAIL;
  nvs_close(handle);
  if (!erased || committed != ESP_OK) return false;
  load();
  return true;
}
