#include "app/button.h"
#include "app/power.h"
#include "devices/ds3231.h"
#include "network/ota_manifest.h"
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
  constexpr uint32_t firstTimeout = Settings::SCREEN_TIMEOUT_MS[0];
  power.touch(100);
  if (power.shouldSleep(100 + firstTimeout - 1, 0)) return false;
  if (!power.shouldSleep(100 + firstTimeout, 0)) return false;
  if (power.shouldSleep(100 + firstTimeout, Settings::SCREEN_TIMEOUT_OFF)) return false;
  if (power.shouldSleep(100 + firstTimeout, 255)) return false;
  power.sleeping = true;
  if (power.shouldSleep(100 + firstTimeout, 0)) return false;
  power.sleeping = false;
  constexpr uint32_t half = firstTimeout / 2;
  power.touch(UINT32_MAX - (half - 1));
  return !power.shouldSleep(half - 1, 0) && power.shouldSleep(half, 0);
}
static_assert(powerBoundaries(), "screen timeout, blocking and timer rollover");

constexpr bool buttonGestures() {
  using Event = Button::Event;
  Button ai;
  Button screen;
  if (ai.update(true, 0) != Event::None || ai.update(true, 900) != Event::None)
    return false;
  if (ai.update(false, 901) != Event::None || ai.update(false, 1151) != Event::None)
    return false;
  screen.update(false, 901);
  screen.update(false, 1151);
  if (screen.update(true, 1200) != Event::None ||
      screen.update(false, 1205) != Event::None || screen.update(false, 1240) != Event::None)
    return false;
  if (ai.update(true, 1250) != Event::None || ai.update(true, 1275) != Event::Pressed ||
      ai.update(true, 1699) != Event::None || ai.update(true, 1700) != Event::Held ||
      ai.update(true, 1900) != Event::None)
    return false;
  if (ai.update(false, 1950) != Event::None || ai.update(false, 1975) != Event::HoldReleased)
    return false;
  return screen.update(true, 2000) == Event::None &&
         screen.update(true, 2025) == Event::Pressed &&
         screen.update(false, 2100) == Event::None &&
         screen.update(false, 2125) == Event::ClickReleased;
}

static_assert(buttonGestures(), "separate buttons ignore startup and bounce, emit one hold and distinguish releases");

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

constexpr bool manifestNames() {
  using namespace OtaManifest;
  if (!validImageName("DevKitC-Portable-1.2.0.bin")) return false;
  if (!validImageName("a_b-1.bin")) return false;
  if (validImageName("")) return false;
  if (validImageName(".bin")) return false;
  if (validImageName("image.BIN")) return false;
  if (validImageName("../image.bin")) return false;
  if (validImageName("/ota/portable/image.bin")) return false;
  if (validImageName("C:\\image.bin")) return false;
  if (validImageName("https://evil.example/image.bin")) return false;
  if (validImageName("image..bin")) return false;
  if (validImageName("image.png")) return false;
  char longName[ImageCapacity + 8] = {};
  for (size_t i = 0; i < sizeof longName - 1; ++i) longName[i] = 'a';
  longName[4] = '.'; longName[5] = 'b'; longName[6] = 'i'; longName[7] = 'n';
  return !validImageName(longName);
}

static_assert(manifestNames(), "manifest accepts only a versioned image in the same directory");

constexpr bool manifestDigest() {
  using namespace OtaManifest;
  // SHA-256 of "abc", used to check parsing and formatting round trips.
  constexpr char expected[] =
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  if (!validSha256(expected)) return false;
  if (validSha256("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015a"))
    return false;
  if (validSha256("zz7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"))
    return false;
  uint8_t digest[32] = {};
  if (!parseDigest(expected, digest)) return false;
  if (digest[0] != 0xba || digest[31] != 0xad) return false;
  char text[Sha256Capacity] = {};
  if (!formatDigest(digest, text)) return false;
  return equal(text, expected);
}

static_assert(manifestDigest(), "manifest digest parsing and formatting round trip");

constexpr bool manifestSizes() {
  using namespace OtaManifest;
  if (acceptableSize(0, 0x800000)) return false;
  if (!acceptableSize(1, 0x800000)) return false;
  if (!acceptableSize(0x800000, 0x800000)) return false;
  if (acceptableSize(0x800001, 0x800000)) return false;
  return sameVersion("1.2.0", "1.2.0") && !sameVersion("1.2.0", "1.2") &&
         !sameVersion("1.2.0", "");
}

static_assert(manifestSizes(), "image size must fit the passive slot and versions compare exactly");

constexpr bool manifestUrl() {
  char url[80] = {};
  if (!OtaManifest::imageUrl("https://file.example/ota/portable/manifest.json",
                             "DevKitC-Portable-1.2.0.bin", url, sizeof url))
    return false;
  if (!OtaManifest::equal(url, "https://file.example/ota/portable/DevKitC-Portable-1.2.0.bin"))
    return false;
  char small[16] = {};
  if (OtaManifest::imageUrl("https://file.example/ota/portable/manifest.json",
                            "DevKitC-Portable-1.2.0.bin", small, sizeof small))
    return false;
  return !OtaManifest::imageUrl("https://file.example/manifest.json", "../image.bin", url,
                                sizeof url);
}

static_assert(manifestUrl(), "image URLs stay inside the manifest directory");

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
