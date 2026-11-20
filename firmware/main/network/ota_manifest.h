#pragma once
#include <stddef.h>
#include <stdint.h>

// Pure helpers for the firmware manifest. They have no ESP-IDF dependency so the
// host build can assert them at compile time (see tests/test_logic.cpp).
namespace OtaManifest {

inline constexpr size_t BoardCapacity = 16;
inline constexpr size_t ProjectCapacity = 32;  // esp_app_desc_t.project_name size
inline constexpr size_t VersionCapacity = 32;  // esp_app_desc_t.version size
inline constexpr size_t ImageCapacity = 64;
inline constexpr size_t Sha256Length = 64;
inline constexpr size_t Sha256Capacity = Sha256Length + 1;

struct Fields {
  char board[BoardCapacity] = {};
  char project[ProjectCapacity] = {};
  char version[VersionCapacity] = {};
  char image[ImageCapacity] = {};
  uint32_t size = 0;
  char sha256[Sha256Capacity] = {};
};

constexpr size_t length(const char *text) {
  size_t size = 0;
  while (text[size]) ++size;
  return size;
}

constexpr bool equal(const char *a, const char *b) {
  if (!a || !b) return false;
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

constexpr bool alphanumeric(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// The device only accepts an image name that lives next to the manifest. Absolute
// URLs, path traversal and separators are rejected before any request is sent.
constexpr bool validFileName(const char *name) {
  if (!name || !*name) return false;
  const size_t size = length(name);
  if (size + 1 > ImageCapacity) return false;
  if (name[0] == '.') return false;

  for (size_t i = 0; i < size; ++i) {
    const char c = name[i];
    if (!(alphanumeric(c) || c == '.' || c == '_' || c == '-')) return false;
    if (c == '.' && i + 1 < size && name[i + 1] == '.') return false;
  }
  return true;
}

constexpr bool validImageName(const char *name) {
  if (!validFileName(name)) return false;
  const size_t size = length(name);
  return size >= 5 && equal(name + size - 4, ".bin");
}

constexpr int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

constexpr bool validSha256(const char *hex) {
  if (!hex) return false;
  for (size_t i = 0; i < Sha256Length; ++i)
    if (hexValue(hex[i]) < 0) return false;
  return hex[Sha256Length] == 0;
}

constexpr bool parseDigest(const char *hex, uint8_t digest[32]) {
  if (!validSha256(hex)) return false;
  for (size_t i = 0; i < 32; ++i)
    digest[i] = static_cast<uint8_t>((hexValue(hex[2 * i]) << 4) | hexValue(hex[2 * i + 1]));
  return true;
}

constexpr char hexDigit(uint8_t value) {
  return value < 10 ? static_cast<char>('0' + value) : static_cast<char>('a' + value - 10);
}

constexpr bool formatDigest(const uint8_t digest[32], char hex[Sha256Capacity]) {
  for (size_t i = 0; i < 32; ++i) {
    hex[2 * i] = hexDigit(static_cast<uint8_t>(digest[i] >> 4));
    hex[2 * i + 1] = hexDigit(static_cast<uint8_t>(digest[i] & 0x0f));
  }
  hex[Sha256Length] = 0;
  return true;
}

// An image larger than the passive slot, or an empty one, can never be installed.
constexpr bool acceptableSize(uint32_t size, uint32_t slotSize) {
  return size > 0 && size <= slotSize;
}

// Versions are compared as opaque strings: pointing the manifest at an older image
// is a valid way to downgrade.
constexpr bool sameVersion(const char *a, const char *b) { return equal(a, b); }

// Joins an OTA filename with the directory of the manifest URL.
constexpr bool siblingUrl(const char *manifestUrl, const char *image, char *out, size_t size) {
  if (!manifestUrl || !validFileName(image) || !out || !size) return false;
  size_t end = 0;
  for (size_t i = 0; manifestUrl[i]; ++i)
    if (manifestUrl[i] == '/') end = i + 1;
  if (!end) return false;
  if (end + length(image) + 1 > size) return false;
  for (size_t i = 0; i < end; ++i) out[i] = manifestUrl[i];
  for (size_t i = 0; image[i]; ++i) out[end + i] = image[i];
  out[end + length(image)] = 0;
  return true;
}

constexpr bool imageUrl(const char *manifestUrl, const char *image, char *out, size_t size) {
  return validImageName(image) && siblingUrl(manifestUrl, image, out, size);
}

}  // namespace OtaManifest
