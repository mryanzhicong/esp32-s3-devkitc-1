#include "app/power.h"
#include "devices/ds3231.h"
#include "voice/session.h"
#include "voice/wav.h"

constexpr bool bcdRoundTrip() {
  for (uint8_t value = 0; value < 100; ++value) {
    uint8_t decoded = 0;
    if (!Ds3231::fromBcd(Ds3231::toBcd(value), decoded) || decoded != value)
      return false;
  }
  uint8_t ignored = 0;
  return Ds3231::toBcd(9) == 0x09 && Ds3231::toBcd(59) == 0x59 &&
         !Ds3231::fromBcd(0x0a, ignored) && !Ds3231::fromBcd(0xa0, ignored) &&
         Ds3231::fromBcd(0x99, ignored) && ignored == 99;
}
static_assert(bcdRoundTrip(), "DS3231 BCD conversion stays within 00..99");

constexpr bool rtcDateBoundaries() {
  return Ds3231::validDateTime(2026, 11, 7, 23, 59, 59) &&
         Ds3231::validDateTime(2024, 2, 29, 0, 0, 0) &&
         Ds3231::validDateTime(2000, 2, 29, 12, 0, 0) &&
         Ds3231::validDateTime(2199, 12, 31, 23, 59, 59) &&
         !Ds3231::validDateTime(2025, 2, 29, 0, 0, 0) &&
         !Ds3231::validDateTime(2100, 2, 29, 0, 0, 0) &&
         !Ds3231::validDateTime(1999, 12, 31, 23, 59, 59) &&
         !Ds3231::validDateTime(2200, 1, 1, 0, 0, 0) &&
         !Ds3231::validDateTime(2026, 0, 1, 0, 0, 0) &&
         !Ds3231::validDateTime(2026, 13, 1, 0, 0, 0) &&
         !Ds3231::validDateTime(2026, 1, 0, 0, 0, 0) &&
         !Ds3231::validDateTime(2026, 1, 1, 24, 0, 0) &&
         !Ds3231::validDateTime(2026, 1, 1, 0, 60, 0) &&
         !Ds3231::validDateTime(2026, 1, 1, 0, 0, 60);
}
static_assert(rtcDateBoundaries(), "DS3231 date fields and leap years are bounded");

// These execute during compilation: a failing boundary prevents the build.
// No test runner, task, heap allocation or test code enters the firmware image.
constexpr bool powerBoundaries() {
  ScreenPower power;
  power.touch(100);
  if (power.shouldSleep(10099, 0, false)) return false;
  if (!power.shouldSleep(10100, 0, false)) return false;
  if (power.shouldSleep(10100, 0, true)) return false;
  if (power.shouldSleep(10100, Settings::SCREEN_TIMEOUT_OFF, false)) return false;
  if (power.shouldSleep(10100, 255, false)) return false;
  power.sleeping = true;
  if (power.shouldSleep(10100, 0, false)) return false;
  power.sleeping = false;
  power.touch(UINT32_MAX - 4999);
  return !power.shouldSleep(4999, 0, false) && power.shouldSleep(5000, 0, false);
}
static_assert(powerBoundaries(), "screen timeout, blocking and timer rollover");

constexpr bool boundedRecording() {
  int16_t storage[6] = {77, 0, 0, 0, 0, 88};
  const int16_t input[] = {1, -2, 3, -4, 5, -6};
  RecordingBuffer buffer;
  buffer.append(input, 6);
  if (buffer.frames()) return false;
  buffer.attach(storage + 1, 4);
  buffer.append(input, 3);
  buffer.append(input + 3, 3);
  if (buffer.frames() != 4 || storage[0] != 77 || storage[5] != 88 || storage[4] != -4)
    return false;
  buffer.append(input, 6);
  if (storage[0] != 77 || storage[5] != 88 || buffer.frames() != 4) return false;
  buffer.reset();
  buffer.append(input + 1, 1);
  buffer.append(nullptr, 10);
  return buffer.frames() == 1 && storage[1] == -2;
}
static_assert(boundedRecording(), "recording clamps overflow and can be reused");

constexpr bool sessionLifecycle() {
  int16_t storage[4] = {};
  const int16_t samples[] = {42, -42};
  VoiceSession session;
  session.recording.attach(storage, 4);
  session.capture(samples, 2);
  if (session.recording.frames()) return false;
  session.start(17, true);
  session.capture(samples, 2);
  if (!session.status.workerActive || session.status.stageStartedMs != 17 ||
      session.recording.frames() != 2) return false;
  session.transition(VoiceStage::Uploading, 30, "THINKING");
  session.capture(samples, 2);
  if (session.recording.frames() != 2) return false;
  session.transition(VoiceStage::Error, 31, "1234567890123456789012345678901234567890", 503);
  if (session.status.message[31] || session.status.httpStatus != 503) return false;
  session.start(40, false);
  return !session.status.workerActive && !session.status.httpStatus &&
      !session.recording.frames() && session.status.stage == VoiceStage::Recording;
}
static_assert(sessionLifecycle(), "capture only while recording; new turns clear previous state");

constexpr bool wavContract() {
  uint8_t header[Wav::HEADER_BYTES] = {};
  uint32_t rate = 0, bytes = 0;
  Wav::header(header, 32000);
  if (!Wav::parse(header, rate, bytes) || rate != 16000 || bytes != 32000) return false;
  Wav::header(header, 32000 * 2 * 120, 32000);
  if (!Wav::parse(header, rate, bytes)) return false;
  Wav::put32(header + 40, 32000 * 2 * 120 + 2);
  if (Wav::parse(header, rate, bytes)) return false;
  Wav::header(header, 101);
  if (Wav::parse(header, rate, bytes)) return false;
  Wav::header(header, 0);
  if (Wav::parse(header, rate, bytes)) return false;
  Wav::header(header, 100, 7999);
  if (Wav::parse(header, rate, bytes)) return false;
  Wav::header(header, 100);
  Wav::put16(header + 22, 2);
  if (Wav::parse(header, rate, bytes)) return false;
  Wav::header(header, 100);
  header[0] = 'X';
  if (Wav::parse(header, rate, bytes)) return false;
  Wav::header(header, 100);
  Wav::put32(header + 28, 1);
  return !Wav::parse(header, rate, bytes);
}
static_assert(wavContract(), "WAV formats, lengths, duration and byte rate");
