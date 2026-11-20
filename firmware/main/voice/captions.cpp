#include "voice/captions.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include <algorithm>
#include <cstring>
#include <cstdlib>

namespace {
StaticSemaphore_t mutexStorage;
SemaphoreHandle_t mutex = nullptr;
char *buffers = nullptr;
using VoiceCaptions::Capacity;
using VoiceCaptions::Field;

char *buffer(Field field) { return buffers + (field == Field::Reply ? Capacity : 0); }

bool continuation(char byte) { return (static_cast<unsigned char>(byte) & 0xc0) == 0x80; }

size_t copyUtf8(char *destination, size_t capacity, const char *source) {
  size_t count = std::min(std::strlen(source), capacity - 1);
  while (count && continuation(source[count])) --count;
  std::memcpy(destination, source, count);
  destination[count] = 0;
  return count;
}
}

void VoiceCaptions::begin() {
  if (mutex) return;
  buffers = static_cast<char *>(heap_caps_calloc(2, Capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (buffers) mutex = xSemaphoreCreateMutexStatic(&mutexStorage);
}

void VoiceCaptions::clear() {
  if (!mutex) return;
  xSemaphoreTake(mutex, portMAX_DELAY);
  buffer(Field::Transcript)[0] = 0;
  buffer(Field::Reply)[0] = 0;
  xSemaphoreGive(mutex);
}

void VoiceCaptions::write(Field field, const char *text, bool append) {
  if (!mutex || !text) return;
  xSemaphoreTake(mutex, portMAX_DELAY);
  auto *output = buffer(field);
  const size_t used = append ? std::strlen(output) : 0;
  copyUtf8(output + used, Capacity - used, text);
  xSemaphoreGive(mutex);
}

void VoiceCaptions::writeBase64(Field field, const char *text) {
  if (!mutex || !text) return;
  const auto length = std::strlen(text);
  if (!length || length > ((Capacity + 1) / 3) * 4) return;
  auto *decoded = static_cast<unsigned char *>(heap_caps_malloc(
      length / 4 * 3 + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!decoded) return;
  size_t size = 0;
  if (!mbedtls_base64_decode(decoded, length / 4 * 3, &size,
                            reinterpret_cast<const unsigned char *>(text), length) &&
      size < Capacity && !std::memchr(decoded, 0, size)) {
    decoded[size] = 0;
    write(field, reinterpret_cast<const char *>(decoded));
  }
  free(decoded);
}

unsigned VoiceCaptions::copy(Field field, char *text, size_t capacity) {
  if (!text || !capacity) return 0;
  *text = 0;
  if (!mutex) return 0;
  xSemaphoreTake(mutex, portMAX_DELAY);
  const auto count = copyUtf8(text, capacity, buffer(field));
  xSemaphoreGive(mutex);
  unsigned characters = 0;
  for (size_t i = 0; i < count; ++i) characters += !continuation(text[i]);
  return characters;
}
