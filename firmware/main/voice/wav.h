#pragma once
#include "voice/audio_format.h"

// The gateway contract returns canonical 44-byte mono PCM16 WAV headers.
namespace Wav {
constexpr size_t HEADER_BYTES = 44;
constexpr uint16_t read16(const uint8_t *p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
constexpr uint32_t read32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
constexpr void put16(uint8_t *p, uint16_t value) { p[0] = value; p[1] = value >> 8; }
constexpr void put32(uint8_t *p, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) p[i] = value >> (8 * i);
}
constexpr bool tag(const uint8_t *p, const char *text, size_t length) {
  for (size_t i = 0; i < length; ++i) if (p[i] != uint8_t(text[i])) return false;
  return true;
}
constexpr void header(uint8_t *h, uint32_t pcmBytes, uint32_t rate = VoiceFormat::INPUT_RATE) {
  for (size_t i = 0; i < 4; ++i) { h[i] = "RIFF"[i]; h[36 + i] = "data"[i]; }
  for (size_t i = 0; i < 8; ++i) h[8 + i] = "WAVEfmt "[i];
  put32(h + 4, pcmBytes + 36);
  put32(h + 16, 16);
  put16(h + 20, 1); put16(h + 22, 1);
  put32(h + 24, rate); put32(h + 28, rate * 2);
  put16(h + 32, 2); put16(h + 34, 16);
  put32(h + 40, pcmBytes);
}
constexpr bool parse(const uint8_t *h, uint32_t &rate, uint32_t &pcmBytes) {
  if (!tag(h, "RIFF", 4) || !tag(h + 8, "WAVEfmt ", 8) || !tag(h + 36, "data", 4) ||
      read32(h + 16) != 16 || read16(h + 20) != 1 || read16(h + 22) != 1 ||
      read16(h + 32) != 2 || read16(h + 34) != 16) return false;
  rate = read32(h + 24);
  pcmBytes = read32(h + 40);
  return rate >= 8000 && rate <= 48000 && pcmBytes && !(pcmBytes & 1) &&
      pcmBytes <= rate * 2 * VoiceFormat::MAX_REPLY_SECONDS &&
      read32(h + 28) == rate * 2 && read32(h + 4) == pcmBytes + 36;
}
}
