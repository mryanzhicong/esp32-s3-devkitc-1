#include "network/ota.h"
#include "app/settings.h"
#include "board/board_config.h"
#include "core/helpers.h"
#include "core/task_config.h"
#include "diagnostics/logging.h"
#include "display/screen.h"
#include "network/network.h"
#include "network/ota_manifest.h"
#include "network/wifi.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "nvs.h"
#include "psa/crypto.h"
#include <memory>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {
constexpr char NvsNamespace[] = "ota";
constexpr char NvsUserKey[] = "user";
constexpr char NvsPasswordKey[] = "password";
constexpr char NvsUrlKey[] = "url";
constexpr char NvsConfigKey[] = "config";
constexpr char NvsBadVersionKey[] = "bad-version";

constexpr size_t UrlCapacity = 192;
constexpr size_t AuthorizationCapacity = 192;
constexpr size_t CredentialCapacity = 64;
constexpr size_t ManifestBodyCapacity = 4096;
constexpr size_t ErrorCapacity = 64;
constexpr uint32_t ReadBackChunk = 4096;

// Start checking after boot, then use the configured interval.
constexpr uint32_t FirstCheckDelayMs = 20000;
// A new image is confirmed once the UI is up for a minute and the manifest was read.
constexpr uint32_t ConfirmStableMs = 60000;
constexpr uint32_t ConfirmDeadlineMs = 10 * 60 * 1000;
// While an image waits for confirmation, retry the manifest fetch even when
// automatic updates are off; the fetch is the proof that the new image works.
constexpr uint32_t ConfirmCheckRetryMs = 30000;
constexpr uint32_t WorkerRetryMs = 5000;

enum class Stage : uint8_t { Idle, Checking, Downloading, Waiting, Writing, Verifying, Reboot, Failed };
enum class Request : uint8_t { None, Check, ScheduledCheck, Install, AutoInstall };

const char *stageName(Stage stage) {
  switch (stage) {
    case Stage::Idle: return "idle";
    case Stage::Checking: return "checking";
    case Stage::Downloading: return "downloading";
    case Stage::Waiting: return "waiting";
    case Stage::Writing: return "writing";
    case Stage::Verifying: return "verifying";
    case Stage::Reboot: return "reboot";
    case Stage::Failed: return "failed";
  }
  return "idle";
}

bool stageBusy(Stage stage) {
  return stage == Stage::Checking || stage == Stage::Downloading || stage == Stage::Waiting ||
         stage == Stage::Writing || stage == Stage::Verifying;
}

struct Credentials {
  char user[CredentialCapacity] = {};
  char password[CredentialCapacity] = {};
};

struct Shared {
  OtaStatus published;
  OtaManifest::Fields candidate;  // valid while published.candidate is not empty
  char manualVersion[sizeof(OtaManifest::Fields::version)] = {};
  Credentials credentials;
  OtaReleaseNotes candidateNotes;
  Request request = Request::None;
  bool active = false;
  bool ready = false;
  bool pending = false;       // the running image waits for esp_ota_mark_app_valid_cancel_rollback()
  bool manifestSeen = false;  // a manifest was fetched since boot, the confirmation requirement
  bool configured = false;
  bool configBusy = false;    // a web/console write is updating the OTA config
  char url[UrlCapacity] = {};
  bool autoUpdate = false;
  uint32_t checkIntervalMs = Settings::OTA_CHECK_INTERVAL_MS[Settings::OTA_CHECK_INTERVAL_DEFAULT];
  bool idle = false;
  bool voiceBusy = false;
  bool firstCheckStarted = false;
  bool workerAllocationFailed = false;
  uint32_t bootMs = 0;
  uint32_t lastCheckMs = 0;
  uint32_t workerFailureMs = 0;
};

portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;
Shared shared;

void copyText(char *out, size_t size, const char *text) {
  if (!size) return;
  const char *source = text ? text : "";
  const size_t length = strnlen(source, size - 1);
  memcpy(out, source, length);
  out[length] = '\0';
}

void localTime(char *out, size_t size) {
  const time_t now = ::time(nullptr);
  struct tm local{};
  if (!localtime_r(&now, &local) || local.tm_year + 1900 < 2020) {
    copyText(out, size, "--:--:--");
    return;
  }
  snprintf(out, size, "%02d:%02d:%02d", local.tm_hour, local.tm_min, local.tm_sec);
}

void publishStage(Stage stage, const char *result = nullptr) {
  portENTER_CRITICAL(&stateLock);
  copyText(shared.published.stage, sizeof shared.published.stage, stageName(stage));
  shared.published.busy = stageBusy(stage);
  shared.published.progress = 0;
  if (result) copyText(shared.published.result, sizeof shared.published.result, result);
  portEXIT_CRITICAL(&stateLock);
}

void publishProgress(uint8_t percent) {
  portENTER_CRITICAL(&stateLock);
  shared.published.progress = percent;
  portEXIT_CRITICAL(&stateLock);
}

bool fail(char *error, size_t size, const char *message) {
  copyText(error, size, message);
  return false;
}

bool readStoredString(const char *key, char *out, size_t size) {
  nvs_handle_t handle;
  if (nvs_open(NvsNamespace, NVS_READONLY, &handle) != ESP_OK) return false;
  size_t length = size;
  const esp_err_t err = nvs_get_str(handle, key, out, &length);
  nvs_close(handle);
  return err == ESP_OK && out[0];
}

bool storeString(const char *key, const char *value) {
  nvs_handle_t handle;
  if (nvs_open(NvsNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
  const esp_err_t written = nvs_set_str(handle, key, value);
  const esp_err_t committed = written == ESP_OK ? nvs_commit(handle) : written;
  nvs_close(handle);
  return written == ESP_OK && committed == ESP_OK;
}

bool eraseKey(const char *key) {
  nvs_handle_t handle;
  if (nvs_open(NvsNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
  const esp_err_t erased = nvs_erase_key(handle, key);
  const bool present = erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND;
  const esp_err_t committed = present ? nvs_commit(handle) : erased;
  nvs_close(handle);
  return present && committed == ESP_OK;
}

void recordBadVersion(const char *version) {
  if (!version || !version[0]) return;
  storeString(NvsBadVersionKey, version);
  portENTER_CRITICAL(&stateLock);
  copyText(shared.published.badVersion, sizeof shared.published.badVersion, version);
  portEXIT_CRITICAL(&stateLock);
  ESP_LOGW(LogTags::Ota, "Version %s was rolled back and will be skipped", version);
}

void inspectRollback(const esp_app_desc_t &running) {
  const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
  if (!other) return;
  esp_ota_img_states_t state{};
  if (esp_ota_get_state_partition(other, &state) != ESP_OK) return;
  if (state != ESP_OTA_IMG_ABORTED && state != ESP_OTA_IMG_INVALID) return;
  esp_app_desc_t description{};
  if (esp_ota_get_partition_description(other, &description) != ESP_OK) return;
  if (!description.version[0] || OtaManifest::sameVersion(description.version, running.version)) return;
  recordBadVersion(description.version);
}

void loadIdentity() {
  const auto *description = esp_app_get_description();
  const esp_partition_t *running = esp_ota_get_running_partition();
  portENTER_CRITICAL(&stateLock);
  copyText(shared.published.version, sizeof shared.published.version, description->version);
  copyText(shared.published.project, sizeof shared.published.project, description->project_name);
  copyText(shared.published.partition, sizeof shared.published.partition,
           running ? running->label : "");
  portEXIT_CRITICAL(&stateLock);
}

struct StoredConfig {
  char url[UrlCapacity] = {};
  char user[CredentialCapacity] = {};
  char password[CredentialCapacity] = {};
};

bool parseConfigRecord(const char *record, StoredConfig &out) {
  const char *first = record ? strchr(record, '\n') : nullptr;
  if (!first) return false;
  const char *second = strchr(first + 1, '\n');
  if (!second) return false;
  const size_t urlLength = static_cast<size_t>(first - record);
  const size_t userLength = static_cast<size_t>(second - first - 1);
  const size_t passwordLength = strlen(second + 1);
  if (urlLength + 1 > sizeof out.url || userLength + 1 > sizeof out.user ||
      passwordLength + 1 > sizeof out.password)
    return false;
  memcpy(out.url, record, urlLength);
  out.url[urlLength] = 0;
  memcpy(out.user, first + 1, userLength);
  out.user[userLength] = 0;
  memcpy(out.password, second + 1, passwordLength);
  out.password[passwordLength] = 0;
  return out.url[0] != 0;
}

bool readConfigRecord(StoredConfig &out) {
  memset(&out, 0, sizeof out);
  char record[UrlCapacity + 2 * CredentialCapacity + 2] = {};
  if (readStoredString(NvsConfigKey, record, sizeof record) && parseConfigRecord(record, out))
    return true;
  // Backward compatibility: earlier firmware stored url/user/password separately.
  memset(&out, 0, sizeof out);
  readStoredString(NvsUrlKey, out.url, sizeof out.url);
  readStoredString(NvsUserKey, out.user, sizeof out.user);
  readStoredString(NvsPasswordKey, out.password, sizeof out.password);
  return out.url[0] != 0 || (out.user[0] != 0 && out.password[0] != 0);
}

bool writeConfigRecord(const char *url, const char *user, const char *password) {
  char record[UrlCapacity + 2 * CredentialCapacity + 2] = {};
  const int written = snprintf(record, sizeof record, "%s\n%s\n%s", url ? url : "",
                               user ? user : "", password ? password : "");
  return written > 0 && static_cast<size_t>(written) < sizeof record &&
         storeString(NvsConfigKey, record);
}

bool validCredentialText(const char *value) {
  if (!value) return false;
  const size_t length = strlen(value);
  if (length < 1 || length + 1 > CredentialCapacity) return false;
  for (size_t i = 0; i < length; ++i)
    if (value[i] < 32 || value[i] > 126) return false;
  return true;
}

void resolveCredentials(const StoredConfig &stored, Credentials &out) {
  memset(&out, 0, sizeof out);
  if (stored.user[0] && stored.password[0]) {
    copyText(out.user, sizeof out.user, stored.user);
    copyText(out.password, sizeof out.password, stored.password);
  }
}

bool beginConfigWrite() {
  bool allowed = false;
  portENTER_CRITICAL(&stateLock);
  allowed = shared.ready && !shared.configBusy && !shared.active && !shared.published.busy &&
            shared.request == Request::None;
  if (allowed) shared.configBusy = true;
  portEXIT_CRITICAL(&stateLock);
  return allowed;
}

void endConfigWrite() {
  portENTER_CRITICAL(&stateLock);
  shared.configBusy = false;
  portEXIT_CRITICAL(&stateLock);
}

void publishConfig(const StoredConfig &stored) {
  Credentials credentials;
  resolveCredentials(stored, credentials);
  portENTER_CRITICAL(&stateLock);
  copyText(shared.url, sizeof shared.url, stored.url);
  shared.credentials = credentials;
  shared.configured = shared.url[0] != 0 && credentials.user[0] != 0 &&
                      credentials.password[0] != 0;
  shared.published.configured = shared.configured;
  portEXIT_CRITICAL(&stateLock);
}

void currentUrl(char *out, size_t size) {
  portENTER_CRITICAL(&stateLock);
  copyText(out, size, shared.url);
  portEXIT_CRITICAL(&stateLock);
}

bool buildAuthorization(char *out, size_t size) {
  Credentials credentials;
  portENTER_CRITICAL(&stateLock);
  credentials = shared.credentials;
  portEXIT_CRITICAL(&stateLock);
  if (!credentials.user[0] || !credentials.password[0]) return false;
  char pair[2 * CredentialCapacity + 1] = {};
  const int length = snprintf(pair, sizeof pair, "%s:%s", credentials.user, credentials.password);
  if (length <= 0 || static_cast<size_t>(length) >= sizeof pair) return false;
  unsigned char encoded[4 * CredentialCapacity] = {};
  size_t encodedLength = 0;
  if (mbedtls_base64_encode(encoded, sizeof encoded, &encodedLength,
                            reinterpret_cast<const unsigned char *>(pair), length) != 0)
    return false;
  const int written = snprintf(out, size, "Basic %.*s", static_cast<int>(encodedLength), encoded);
  return written > 0 && static_cast<size_t>(written) < size;
}

void parseReleaseNotes(const cJSON *manifest, OtaReleaseNotes &release) {
  const auto *date = cJSON_GetObjectItemCaseSensitive(manifest, "released_at");
  if (cJSON_IsString(date) && strlen(date->valuestring) == sizeof release.date - 1)
    copyText(release.date, sizeof release.date, date->valuestring);
  const auto *notes = cJSON_GetObjectItemCaseSensitive(manifest, "notes");
  if (!cJSON_IsArray(notes)) return;
  size_t used = 0;
  const cJSON *note = nullptr;
  cJSON_ArrayForEach(note, notes) {
    if (!cJSON_IsString(note) || !note->valuestring[0]) continue;
    const size_t length = strlen(note->valuestring);
    if (length >= sizeof release.text - used - (used != 0)) break;
    if (used) release.text[used++] = '\n';
    memcpy(release.text + used, note->valuestring, length + 1);
    used += length;
  }
}

bool parseManifest(const char *body, OtaManifest::Fields &fields, OtaReleaseNotes &notes,
                   char *error, size_t errorSize) {
  cJSON *json = cJSON_Parse(body);
  if (!json) return fail(error, errorSize, "清单不是有效 JSON");
  const auto copyString = [](const cJSON *item, char *out, size_t size) {
    if (!cJSON_IsString(item)) return false;
    const size_t length = strlen(item->valuestring);
    if (length + 1 > size) return false;
    memcpy(out, item->valuestring, length + 1);
    return true;
  };
  const cJSON *board = cJSON_GetObjectItemCaseSensitive(json, "board");
  const cJSON *project = cJSON_GetObjectItemCaseSensitive(json, "project");
  const cJSON *version = cJSON_GetObjectItemCaseSensitive(json, "version");
  const cJSON *image = cJSON_GetObjectItemCaseSensitive(json, "image");
  const cJSON *size = cJSON_GetObjectItemCaseSensitive(json, "size");
  const cJSON *sha256 = cJSON_GetObjectItemCaseSensitive(json, "sha256");
  bool ok = copyString(board, fields.board, sizeof fields.board);
  ok = ok && copyString(project, fields.project, sizeof fields.project);
  ok = ok && copyString(version, fields.version, sizeof fields.version);
  ok = ok && copyString(image, fields.image, sizeof fields.image);
  ok = ok && copyString(sha256, fields.sha256, sizeof fields.sha256);
  ok = ok && cJSON_IsNumber(size) && size->valuedouble == size->valueint &&
       size->valueint > 0 && static_cast<double>(static_cast<uint32_t>(size->valueint)) == size->valuedouble;
  if (ok) fields.size = static_cast<uint32_t>(size->valueint);
  if (!ok) {
    cJSON_Delete(json);
    return fail(error, errorSize, "清单字段缺失或超长");
  }
  if (!OtaManifest::equal(fields.board, BoardInfo::ID)) {
    cJSON_Delete(json);
    return fail(error, errorSize, "清单不是本型号固件");
  }
  if (!OtaManifest::equal(fields.project, esp_app_get_description()->project_name)) {
    cJSON_Delete(json);
    return fail(error, errorSize, "清单不是本工程固件");
  }
  if (!fields.version[0] || !OtaManifest::validImageName(fields.image) ||
      !OtaManifest::validSha256(fields.sha256)) {
    cJSON_Delete(json);
    return fail(error, errorSize, "清单的版本、镜像名或摘要无效");
  }
  parseReleaseNotes(json, notes);
  cJSON_Delete(json);
  return true;
}

bool httpGetManifest(const char *url, OtaManifest::Fields &fields, OtaReleaseNotes &notes,
                     char *error, size_t errorSize) {
  if (strncmp(url, "https://", 8) != 0)
    return fail(error, errorSize, "清单地址必须使用 HTTPS");
  esp_http_client_config_t config = {};
  config.url = url;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.timeout_ms = 15000;
  config.disable_auto_redirect = true;
  config.buffer_size = 512;
  config.buffer_size_tx = 512;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) return fail(error, errorSize, "内存不足");
  char authorization[AuthorizationCapacity] = {};
  if (buildAuthorization(authorization, sizeof authorization))
    esp_http_client_set_header(client, "Authorization", authorization);
  esp_http_client_set_header(client, "Accept", "application/json");

  size_t used = 0;
  bool opened = false;
  int status = 0;
  int64_t contentLength = -1;
  const esp_err_t openError = esp_http_client_open(client, 0);
  if (openError == ESP_OK) {
    contentLength = esp_http_client_fetch_headers(client);
    status = esp_http_client_get_status_code(client);
    opened = true;
  }
  if (!opened) {
    snprintf(error, errorSize, "连接清单失败：%s", esp_err_to_name(openError));
    esp_http_client_cleanup(client);
    return false;
  }
  if (status == 401 || status == 403) {
    esp_http_client_cleanup(client);
    return fail(error, errorSize, "下载账号被拒绝");
  }
  if (status != 200) {
    esp_http_client_cleanup(client);
    snprintf(error, errorSize, "清单返回 HTTP %d", status);
    return false;
  }
  if (contentLength <= 0 || contentLength >= static_cast<int64_t>(ManifestBodyCapacity)) {
    esp_http_client_cleanup(client);
    return fail(error, errorSize, "清单大小异常");
  }
  const size_t length = static_cast<size_t>(contentLength);
  const std::unique_ptr<char, decltype(&free)> body(
      static_cast<char *>(heap_caps_malloc(length + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), free);
  if (!body) {
    esp_http_client_cleanup(client);
    return fail(error, errorSize, "内存不足");
  }
  while (used < length) {
    const int bytes = esp_http_client_read(client, body.get() + used, length - used);
    if (bytes <= 0) break;
    used += bytes;
  }
  const bool complete = esp_http_client_is_complete_data_received(client);
  esp_http_client_cleanup(client);
  if (!complete || used != length)
    return fail(error, errorSize, "清单下载不完整");
  body.get()[used] = 0;
  return parseManifest(body.get(), fields, notes, error, errorSize);
}

bool partitionDigest(const esp_partition_t *slot, uint32_t length, char hex[OtaManifest::Sha256Capacity]) {
  uint8_t *buffer =
      static_cast<uint8_t *>(heap_caps_malloc(ReadBackChunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buffer) buffer = static_cast<uint8_t *>(heap_caps_malloc(ReadBackChunk, MALLOC_CAP_8BIT));
  if (!buffer) return false;
  bool ok = psa_crypto_init() == PSA_SUCCESS;
  psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
  if (ok) ok = psa_hash_setup(&operation, PSA_ALG_SHA_256) == PSA_SUCCESS;
  uint32_t offset = 0;
  while (ok && offset < length) {
    uint32_t chunk = length - offset;
    if (chunk > ReadBackChunk) chunk = ReadBackChunk;
    if (esp_partition_read(slot, offset, buffer, chunk) != ESP_OK) {
      ok = false;
      break;
    }
    ok = psa_hash_update(&operation, buffer, chunk) == PSA_SUCCESS;
    offset += chunk;
  }
  uint8_t digest[32] = {};
  size_t digestLength = 0;
  if (ok)
    ok = psa_hash_finish(&operation, digest, sizeof digest, &digestLength) == PSA_SUCCESS &&
         digestLength == sizeof digest;
  if (!ok) psa_hash_abort(&operation);
  free(buffer);
  if (!ok) return false;
  return OtaManifest::formatDigest(digest, hex);
}

bool downloadImage(const char *url, char *image, const OtaManifest::Fields &fields,
                   char *error, size_t errorSize) {
  if (strncmp(url, "https://", 8) != 0)
    return fail(error, errorSize, "固件下载地址必须使用 HTTPS");
  char authorization[AuthorizationCapacity] = {};
  if (!buildAuthorization(authorization, sizeof authorization))
    return fail(error, errorSize, "下载账号无效");

  esp_http_client_config_t config = {};
  config.url = url;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.timeout_ms = 30000;
  config.buffer_size = ReadBackChunk;
  config.buffer_size_tx = 512;
  config.disable_auto_redirect = true;
  const std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> client(
      esp_http_client_init(&config), esp_http_client_cleanup);
  if (!client) return fail(error, errorSize, "内存不足");
  if (esp_http_client_set_header(client.get(), "Authorization", authorization) != ESP_OK)
    return fail(error, errorSize, "无法设置下载凭据");
  const esp_err_t opened = esp_http_client_open(client.get(), 0);
  if (opened != ESP_OK) {
    snprintf(error, errorSize, "开始下载失败：%s", esp_err_to_name(opened));
    return false;
  }

  // Handle the original response directly. Never issue a request to Location.
  const int64_t contentLength = esp_http_client_fetch_headers(client.get());
  const int status = esp_http_client_get_status_code(client.get());
  if (status >= 300 && status < 400)
    return fail(error, errorSize, "下载地址被重定向，已拒绝");
  if (status == 401 || status == 403)
    return fail(error, errorSize, "下载账号被拒绝");
  if (status != 200) {
    snprintf(error, errorSize, "镜像返回 HTTP %d", status);
    return false;
  }
  if (contentLength != fields.size)
    return fail(error, errorSize, "镜像大小与清单不符");

  constexpr int DescriptionOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
  constexpr int HeaderLength = DescriptionOffset + sizeof(esp_app_desc_t);
  static_assert(HeaderLength <= ReadBackChunk);
  if (fields.size < HeaderLength ||
      esp_http_client_read_response(client.get(), image, HeaderLength) != HeaderLength)
    return fail(error, errorSize, "读取镜像头失败");

  esp_app_desc_t description = {};
  memcpy(&description, image + DescriptionOffset, sizeof description);
  if (static_cast<uint8_t>(image[0]) != ESP_IMAGE_HEADER_MAGIC ||
      description.magic_word != ESP_APP_DESC_MAGIC_WORD)
    return fail(error, errorSize, "镜像头无效");
  if (strncmp(description.project_name, fields.project, sizeof description.project_name) != 0)
    return fail(error, errorSize, "镜像工程名不匹配");
  if (strncmp(description.version, fields.version, sizeof description.version) != 0)
    return fail(error, errorSize, "镜像版本与清单不符");

  uint32_t downloaded = HeaderLength;
  while (downloaded < fields.size) {
    const uint32_t chunk = std::min(fields.size - downloaded, ReadBackChunk);
    const int received = esp_http_client_read(client.get(), image + downloaded, chunk);
    if (received <= 0) break;
    downloaded += received;
    publishProgress(static_cast<uint8_t>(downloaded * 100u / fields.size));
    vTaskDelay(1);
  }
  if (downloaded != fields.size || !esp_http_client_is_complete_data_received(client.get()))
    return fail(error, errorSize, "下载不完整");
  return true;
}

bool isVoiceBusy() {
  portENTER_CRITICAL(&stateLock);
  const bool busy = shared.voiceBusy;
  portEXIT_CRITICAL(&stateLock);
  return busy;
}

bool writeImage(const esp_partition_t *slot, const char *image, uint32_t size,
                char *error, size_t errorSize) {
  // Stage writes in internal RAM so Flash operations can disable the PSRAM cache.
  const std::unique_ptr<char, decltype(&free)> buffer(
      static_cast<char *>(heap_caps_malloc(ReadBackChunk, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      free);
  if (!buffer) return fail(error, errorSize, "写入缓冲区内存不足");

  esp_ota_handle_t handle = 0;
  esp_err_t result = esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &handle);
  if (result != ESP_OK) {
    snprintf(error, errorSize, "无法打开目标分区：%s", esp_err_to_name(result));
    return false;
  }
  uint32_t written = 0;
  while (written < size) {
    const uint32_t chunk = std::min(size - written, ReadBackChunk);
    memcpy(buffer.get(), image + written, chunk);
    result = esp_ota_write(handle, buffer.get(), chunk);
    if (result != ESP_OK) {
      esp_ota_abort(handle);
      snprintf(error, errorSize, "写入固件失败：%s", esp_err_to_name(result));
      return false;
    }
    written += chunk;
    publishProgress(static_cast<uint8_t>(written * 100u / size));
    vTaskDelay(1);
  }

  result = esp_ota_end(handle);
  if (result != ESP_OK) {
    snprintf(error, errorSize, "镜像验证失败：%s", esp_err_to_name(result));
    return false;
  }
  return true;
}

bool installImage(const OtaManifest::Fields &fields, char *error, size_t errorSize) {
  const esp_partition_t *running = esp_ota_get_running_partition();
  const esp_partition_t *slot = esp_ota_get_next_update_partition(nullptr);
  if (!slot) return fail(error, errorSize, "找不到可写入的 OTA 分区");
  if (running && slot->address == running->address) return fail(error, errorSize, "目标分区正在运行");
  if (!OtaManifest::acceptableSize(fields.size, slot->size))
    return fail(error, errorSize, "镜像大小超出目标分区");
  char manifestUrl[UrlCapacity] = {};
  currentUrl(manifestUrl, sizeof manifestUrl);
  char url[UrlCapacity] = {};
  if (!OtaManifest::imageUrl(manifestUrl, fields.image, url, sizeof url))
    return fail(error, errorSize, "镜像名无效");

  std::unique_ptr<char, decltype(&free)> image(
      static_cast<char *>(heap_caps_malloc(fields.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
      free);
  if (!image) return fail(error, errorSize, "PSRAM 不足，无法暂存固件");
  publishStage(Stage::Downloading, "正在下载固件");
  ESP_LOGI(LogTags::Ota, "Downloading %s to PSRAM", fields.version);
  if (!downloadImage(url, image.get(), fields, error, errorSize)) return false;
  ESP_LOGI(LogTags::Ota, "Download complete in PSRAM");

  if (isVoiceBusy()) {
    publishStage(Stage::Waiting, "等待语音结束");
    ESP_LOGI(LogTags::Ota, "Waiting for voice turn to finish");
    do {
      vTaskDelay(pdMS_TO_TICKS(50));
    } while (isVoiceBusy());
  }

  publishStage(Stage::Writing, "正在写入固件");
  ESP_LOGI(LogTags::Ota, "Writing %s to <%s>", fields.version, slot->label);
  if (!writeImage(slot, image.get(), fields.size, error, errorSize)) return false;
  image.reset();

  publishStage(Stage::Verifying, "正在校验固件");
  char digest[OtaManifest::Sha256Capacity] = {};
  if (!partitionDigest(slot, fields.size, digest))
    return fail(error, errorSize, "回读固件失败");
  if (!OtaManifest::equal(digest, fields.sha256))
    return fail(error, errorSize, "SHA-256 与清单不符");

  const esp_err_t switched = esp_ota_set_boot_partition(slot);
  if (switched != ESP_OK) {
    snprintf(error, errorSize, "切换启动分区失败：%s", esp_err_to_name(switched));
    return false;
  }
  publishStage(Stage::Reboot, "固件已写入，正在重启");
  ESP_LOGI(LogTags::Ota, "Installed %s on <%s>", fields.version, slot->label);
  portENTER_CRITICAL(&stateLock);
  memset(&shared.candidate, 0, sizeof shared.candidate);
  shared.published.candidate[0] = 0;
  copyText(shared.published.result, sizeof shared.published.result, "固件已更新，正在重启");
  portEXIT_CRITICAL(&stateLock);
  vTaskDelay(pdMS_TO_TICKS(800));
  esp_restart();
  return true;
}

void clearCandidate() {
  portENTER_CRITICAL(&stateLock);
  memset(&shared.candidate, 0, sizeof shared.candidate);
  shared.published.candidate[0] = 0;
  portEXIT_CRITICAL(&stateLock);
}

bool storeCandidate(const OtaManifest::Fields &fields, const OtaReleaseNotes &notes, Request request) {
  char result[64] = {};
  snprintf(result, sizeof result, "发现新版本 %s", fields.version);
  portENTER_CRITICAL(&stateLock);
  const bool changed = !OtaManifest::sameVersion(shared.published.candidate, fields.version);
  const bool confirm = request == Request::Check || (request == Request::Install && changed);
  if (confirm) copyText(shared.manualVersion, sizeof shared.manualVersion, fields.version);
  shared.candidate = fields;
  shared.candidateNotes = notes;
  copyText(shared.published.candidate, sizeof shared.published.candidate, fields.version);
  copyText(shared.published.result, sizeof shared.published.result, result);
  const bool install = (request == Request::Install && !confirm) ||
      (request == Request::AutoInstall && !OtaManifest::sameVersion(shared.manualVersion, fields.version));
  portEXIT_CRITICAL(&stateLock);
  return install;
}

void runInstall();

void runCheck(Request request) {
  publishStage(Stage::Checking, "正在检查更新");
  OtaManifest::Fields fields;
  char error[ErrorCapacity] = {};
  OtaReleaseNotes notes;
  char manifestUrl[UrlCapacity] = {};
  currentUrl(manifestUrl, sizeof manifestUrl);
  bool fetched = httpGetManifest(manifestUrl, fields, notes, error, sizeof error);
  if (fetched) {
    const auto *slot = esp_ota_get_next_update_partition(nullptr);
    if (!slot || !OtaManifest::acceptableSize(fields.size, slot->size))
      fetched = fail(error, sizeof error, "镜像大小超出可用分区");
  }
  char checked[16] = {};
  localTime(checked, sizeof checked);
  portENTER_CRITICAL(&stateLock);
  copyText(shared.published.lastCheck, sizeof shared.published.lastCheck, checked);
  shared.firstCheckStarted = true;
  shared.lastCheckMs = uptime_ms();
  if (fetched) shared.manifestSeen = true;
  portEXIT_CRITICAL(&stateLock);
  if (!fetched) {
    clearCandidate();
    ESP_LOGW(LogTags::Ota, "Manifest check failed: %s", error);
    publishStage(Stage::Failed, error);
    return;
  }
  char running[32] = {};
  char bad[32] = {};
  portENTER_CRITICAL(&stateLock);
  copyText(running, sizeof running, shared.published.version);
  copyText(bad, sizeof bad, shared.published.badVersion);
  portEXIT_CRITICAL(&stateLock);
  if (OtaManifest::sameVersion(fields.version, running)) {
    clearCandidate();
    publishStage(Stage::Idle, "已是最新版本");
    return;
  }
  if (bad[0] && OtaManifest::sameVersion(fields.version, bad)) {
    clearCandidate();
    publishStage(Stage::Idle, "跳过已知问题版本");
    return;
  }
  if (storeCandidate(fields, notes, request)) runInstall();
  else publishStage(Stage::Idle);
}

void runInstall() {
  OtaManifest::Fields fields;
  portENTER_CRITICAL(&stateLock);
  fields = shared.candidate;
  const bool ready = shared.published.candidate[0] != 0;
  portEXIT_CRITICAL(&stateLock);
  if (!ready) {
    publishStage(Stage::Idle, "没有可安装的版本");
    return;
  }
  char error[ErrorCapacity] = {};
  if (!installImage(fields, error, sizeof error)) {
    ESP_LOGE(LogTags::Ota, "Install failed: %s", error);
    publishStage(Stage::Failed, error);
    // Do not retry the same image on every loop; the next scheduled check decides.
    clearCandidate();
    portENTER_CRITICAL(&stateLock);
    shared.lastCheckMs = uptime_ms();
    portEXIT_CRITICAL(&stateLock);
  }
}

void worker(void *) {
  portENTER_CRITICAL(&stateLock);
  const Request request = shared.request;
  shared.request = Request::None;
  shared.active = true;
  shared.workerAllocationFailed = false;
  portEXIT_CRITICAL(&stateLock);
  runCheck(request);
  portENTER_CRITICAL(&stateLock);
  shared.active = false;
  portEXIT_CRITICAL(&stateLock);
  vTaskDelete(nullptr);
}

bool requestUpdate(Request request) {
  const bool connected = NetworkServices::connected();
  const uint32_t now = uptime_ms();
  const bool background = request == Request::ScheduledCheck || request == Request::AutoInstall;
  portENTER_CRITICAL(&stateLock);
  const bool hasCandidate = shared.published.candidate[0] != 0;
  const bool canAutoInstall = shared.autoUpdate && shared.idle && !shared.pending && hasCandidate &&
      !OtaManifest::sameVersion(shared.manualVersion, shared.published.candidate);
  const bool allowed =
      (request != Request::AutoInstall || canAutoInstall) &&
      (request != Request::Install || hasCandidate) &&
      (!background || !shared.workerAllocationFailed || now - shared.workerFailureMs >= WorkerRetryMs);
  const bool accepted =
      allowed && shared.ready && shared.configured && connected && !shared.active &&
      shared.request == Request::None && !shared.published.busy && !shared.configBusy;
  if (accepted) shared.request = request;
  portEXIT_CRITICAL(&stateLock);
  if (!accepted) return false;
  if (xTaskCreate(worker, "ota", TaskConfig::OTA_STACK, nullptr, TaskConfig::OTA_PRIORITY,
                  nullptr) == pdPASS) return true;

  portENTER_CRITICAL(&stateLock);
  shared.request = Request::None;
  shared.workerAllocationFailed = true;
  shared.workerFailureMs = now;
  copyText(shared.published.result, sizeof shared.published.result, "片内内存不足，未启动固件更新");
  portEXIT_CRITICAL(&stateLock);
  ESP_LOGW(LogTags::Ota, "Not enough memory to start update task");
  return false;
}

void confirmPending(uint32_t now) {
  bool pending = false;
  bool seen = false;
  portENTER_CRITICAL(&stateLock);
  pending = shared.pending;
  seen = shared.manifestSeen;
  portEXIT_CRITICAL(&stateLock);
  if (!pending) return;
  const uint32_t elapsed = now - shared.bootMs;
  if (elapsed >= ConfirmStableMs && seen && DisplayDriver::ready()) {
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
      portENTER_CRITICAL(&stateLock);
      shared.pending = false;
      shared.published.pendingVerify = false;
      copyText(shared.published.result, sizeof shared.published.result, "新固件已确认");
      portEXIT_CRITICAL(&stateLock);
      ESP_LOGI(LogTags::Ota, "New image confirmed");
    } else {
      ESP_LOGW(LogTags::Ota, "Rollback confirmation failed");
    }
    return;
  }
  if (elapsed < ConfirmDeadlineMs) return;
  char networks[1][33] = {};
  if (!WifiManager::savedNetworks(networks, 1)) return;
  ESP_LOGW(LogTags::Ota, "New image was not confirmed in %u ms; restarting to roll back",
           static_cast<unsigned>(ConfirmDeadlineMs));
  publishStage(Stage::Reboot, "新固件未确认，正在回滚");
  vTaskDelay(pdMS_TO_TICKS(200));
  esp_restart();
}
}  // namespace

bool OtaUpdater::begin() {
  if (shared.ready) return true;
  shared.bootMs = uptime_ms();
  loadIdentity();
  const auto *description = esp_app_get_description();
  StoredConfig stored;
  readConfigRecord(stored);
  Credentials credentials;
  resolveCredentials(stored, credentials);
  const bool loaded = credentials.user[0] && credentials.password[0];
  char url[UrlCapacity] = {};
  copyText(url, sizeof url, stored.url);
  portENTER_CRITICAL(&stateLock);
  shared.credentials = credentials;
  copyText(shared.url, sizeof shared.url, url);
  shared.configured = loaded && shared.url[0] != 0;
  shared.published.configured = shared.configured;
  portEXIT_CRITICAL(&stateLock);
  char bad[sizeof shared.published.badVersion] = {};
  if (readStoredString(NvsBadVersionKey, bad, sizeof bad)) {
    portENTER_CRITICAL(&stateLock);
    copyText(shared.published.badVersion, sizeof shared.published.badVersion, bad);
    portEXIT_CRITICAL(&stateLock);
  }
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state{};
  const bool pending = esp_ota_get_state_partition(running, &state) == ESP_OK &&
                       state == ESP_OTA_IMG_PENDING_VERIFY;
  inspectRollback(*description);
  portENTER_CRITICAL(&stateLock);
  shared.pending = pending;
  shared.published.pendingVerify = pending;
  if (pending) copyText(shared.published.result, sizeof shared.published.result, "新固件待确认");
  portEXIT_CRITICAL(&stateLock);
  if (pending) ESP_LOGI(LogTags::Ota, "Running image is pending confirmation");
  portENTER_CRITICAL(&stateLock);
  shared.ready = true;
  portEXIT_CRITICAL(&stateLock);
  char partition[12] = {};
  portENTER_CRITICAL(&stateLock);
  copyText(partition, sizeof partition, shared.published.partition);
  portEXIT_CRITICAL(&stateLock);
  ESP_LOGI(LogTags::Ota, "Version %s on <%s>, credentials %s", description->version, partition,
           shared.configured ? "ready" : "missing");
  return true;
}

void OtaUpdater::update(uint32_t now) {
  if (!shared.ready) return;
  confirmPending(now);
  bool configured = false, autoUpdate = false, pendingVerify = false, manifestSeen = false;
  bool firstCheckStarted = false;
  uint32_t bootMs = 0, lastCheckMs = 0, checkIntervalMs = 0;
  portENTER_CRITICAL(&stateLock);
  configured = shared.configured;
  autoUpdate = shared.autoUpdate;
  pendingVerify = shared.pending;
  manifestSeen = shared.manifestSeen;
  firstCheckStarted = shared.firstCheckStarted;
  bootMs = shared.bootMs;
  lastCheckMs = shared.lastCheckMs;
  checkIntervalMs = shared.checkIntervalMs;
  portEXIT_CRITICAL(&stateLock);
  const bool connected = NetworkServices::connected();
  if (configured && connected) {
    // A manually installed image still needs one manifest fetch to be confirmed,
    // even when the automatic-update switch is off. Regular checks and automatic
    // installs remain gated by autoUpdate below.
    if (pendingVerify && !manifestSeen) {
      const bool due = firstCheckStarted ? now - lastCheckMs >= ConfirmCheckRetryMs
                                         : now - bootMs >= FirstCheckDelayMs;
      if (due && requestUpdate(Request::ScheduledCheck)) return;
    }
    if (autoUpdate) {
      const bool due = firstCheckStarted ? now - lastCheckMs >= checkIntervalMs
                                         : now - bootMs >= FirstCheckDelayMs;
      if (due && requestUpdate(Request::ScheduledCheck)) return;
      requestUpdate(Request::AutoInstall);
    }
  }
}

OtaStatus OtaUpdater::status() {
  OtaStatus copy;
  portENTER_CRITICAL(&stateLock);
  copy = shared.published;
  copyText(copy.url, sizeof copy.url, shared.url);
  copy.userSet = shared.credentials.user[0] != 0;
  copy.passwordSet = shared.credentials.password[0] != 0;
  portEXIT_CRITICAL(&stateLock);
  return copy;
}

bool OtaUpdater::busy() {
  portENTER_CRITICAL(&stateLock);
  const bool active = shared.published.busy || shared.active || shared.configBusy ||
                      shared.request != Request::None;
  portEXIT_CRITICAL(&stateLock);
  return active;
}

bool OtaUpdater::pendingVerify() {
  portENTER_CRITICAL(&stateLock);
  const bool pending = shared.pending;
  portEXIT_CRITICAL(&stateLock);
  return pending;
}

bool OtaUpdater::checkNow() { return requestUpdate(Request::Check); }

bool OtaUpdater::installNow() { return requestUpdate(Request::Install); }

bool OtaUpdater::candidateNotes(const char *version, OtaReleaseNotes &release) {
  portENTER_CRITICAL(&stateLock);
  const bool matches = version[0] && OtaManifest::sameVersion(version, shared.published.candidate);
  if (matches) release = shared.candidateNotes;
  portEXIT_CRITICAL(&stateLock);
  return matches;
}

void OtaUpdater::setActivity(bool idle, bool voiceBusy) {
  portENTER_CRITICAL(&stateLock);
  shared.idle = idle;
  shared.voiceBusy = voiceBusy;
  portEXIT_CRITICAL(&stateLock);
}

void OtaUpdater::setSchedule(bool autoInstall, uint32_t checkIntervalMs) {
  portENTER_CRITICAL(&stateLock);
  shared.autoUpdate = autoInstall;
  shared.checkIntervalMs = checkIntervalMs;
  portEXIT_CRITICAL(&stateLock);
}

bool OtaUpdater::saveCredentials(const char *username, const char *password) {
  if (!validCredentialText(username) || !validCredentialText(password)) return false;
  if (!beginConfigWrite()) return false;
  char url[UrlCapacity] = {};
  currentUrl(url, sizeof url);
  StoredConfig next;
  copyText(next.url, sizeof next.url, url);
  copyText(next.user, sizeof next.user, username);
  copyText(next.password, sizeof next.password, password);
  const bool saved = url[0] && writeConfigRecord(next.url, next.user, next.password);
  if (saved) publishConfig(next);
  endConfigWrite();
  return saved;
}

bool OtaUpdater::clearCredentials() {
  if (!beginConfigWrite()) return false;
  char url[UrlCapacity] = {};
  currentUrl(url, sizeof url);
  if (!url[0]) {
    StoredConfig stored;
    readConfigRecord(stored);
    copyText(url, sizeof url, stored.url);
  }
  bool saved = false;
  if (url[0]) {
    StoredConfig next;
    copyText(next.url, sizeof next.url, url);
    saved = writeConfigRecord(next.url, "", "");
    if (saved) publishConfig(next);
  } else {
    // Nothing is configured; drop both the record and the legacy keys.
    eraseKey(NvsConfigKey);
    eraseKey(NvsUserKey);
    eraseKey(NvsPasswordKey);
    StoredConfig empty;
    publishConfig(empty);
    saved = true;
  }
  endConfigWrite();
  return saved;
}

bool OtaUpdater::saveConfig(const char *url, const char *username, const char *password) {
  if (!url || !url[0]) return false;
  const bool hasCredentials = username && username[0] && password && password[0];
  if (hasCredentials && (!validCredentialText(username) || !validCredentialText(password)))
    return false;
  if (!beginConfigWrite()) return false;
  StoredConfig stored;
  readConfigRecord(stored);
  char previousUrl[UrlCapacity] = {};
  portENTER_CRITICAL(&stateLock);
  copyText(previousUrl, sizeof previousUrl, shared.url);
  portEXIT_CRITICAL(&stateLock);
  StoredConfig next;
  copyText(next.url, sizeof next.url, url);
  if (hasCredentials) {
    copyText(next.user, sizeof next.user, username);
    copyText(next.password, sizeof next.password, password);
  } else {
    copyText(next.user, sizeof next.user, stored.user);
    copyText(next.password, sizeof next.password, stored.password);
  }
  const bool saved = writeConfigRecord(next.url, next.user, next.password);
  if (saved) {
    publishConfig(next);
    if (strcmp(previousUrl, url) != 0) {
      clearCandidate();
      portENTER_CRITICAL(&stateLock);
      copyText(shared.published.result, sizeof shared.published.result, "已更换 OTA 服务器");
      portEXIT_CRITICAL(&stateLock);
    }
  }
  endConfigWrite();
  return saved;
}

bool OtaUpdater::credentialsConfigured() {
  portENTER_CRITICAL(&stateLock);
  const bool configured = shared.configured;
  portEXIT_CRITICAL(&stateLock);
  return configured;
}
