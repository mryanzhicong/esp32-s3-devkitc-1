#pragma once
#include <cstddef>

namespace VoiceCaptions {
enum class Field { Transcript, Reply };
constexpr std::size_t Capacity = 16001;

void begin();
void clear();
void write(Field field, const char *text, bool append = false);
void writeBase64(Field field, const char *text);
// Copies a consistent UTF-8 snapshot and returns its code point count.
unsigned copy(Field field, char *text, std::size_t capacity);
}
