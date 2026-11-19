#include "display/voice_page.h"
#include "audio/microphone.h"
#include "display/theme.h"
#include "voice/audio_format.h"
#include <algorithm>
#include <stdio.h>

namespace {
using namespace UiTheme;
void drawRobot(GFXcanvas16 &canvas, int cx, int cy,
               uint16_t outline, uint16_t eyes) {
  canvas.drawFastVLine(cx, cy - 27, 6, outline);
  canvas.fillCircle(cx, cy - 28, 2, eyes);
  canvas.fillRoundRect(cx - 20, cy - 20, 40, 43, 5, rgb(27, 69, 82));
  canvas.drawRoundRect(cx - 20, cy - 20, 40, 43, 5, outline);
  canvas.fillRect(cx - 14, cy - 8, 7, 5, eyes);
  canvas.fillRect(cx + 7, cy - 8, 7, 5, eyes);
  canvas.fillRect(cx - 23, cy - 6, 3, 12, outline);
  canvas.fillRect(cx + 20, cy - 6, 3, 12, outline);
}

void drawAnimation(GFXcanvas16 &canvas, uint32_t now,
                   const VoiceStatus &voice, const MicrophoneStatus &microphone) {
  const int cx = 192, cy = 81;
  if (voice.stage == VoiceStage::Ready) {
    const uint16_t mutedMic = rgb(101, 158, 169);
    canvas.drawRoundRect(cx - 5, cy - 18, 10, 22, 5, mutedMic);
    canvas.drawLine(cx - 10, cy - 4, cx - 10, cy + 4, mutedMic);
    canvas.drawLine(cx + 10, cy - 4, cx + 10, cy + 4, mutedMic);
    canvas.drawLine(cx - 10, cy + 4, cx - 5, cy + 10, mutedMic);
    canvas.drawLine(cx + 10, cy + 4, cx + 5, cy + 10, mutedMic);
    canvas.drawFastVLine(cx, cy + 10, 7, mutedMic);
    canvas.drawFastHLine(cx - 7, cy + 17, 15, mutedMic);
  } else if (voice.stage == VoiceStage::Recording) {
    const uint16_t green = rgb(105, 230, 157);
    const int level = microphone.receiving ? microphone.level : 0;
    const int pulse = static_cast<int>(now / 140 % 4);
    canvas.fillRoundRect(cx - 5, cy - 18, 10, 22, 5, green);
    canvas.drawLine(cx - 10, cy - 4, cx - 10, cy + 4, green);
    canvas.drawLine(cx + 10, cy - 4, cx + 10, cy + 4, green);
    canvas.drawLine(cx - 10, cy + 4, cx - 5, cy + 10, green);
    canvas.drawLine(cx + 10, cy + 4, cx + 5, cy + 10, green);
    canvas.drawFastVLine(cx, cy + 10, 7, green);
    canvas.drawFastHLine(cx - 7, cy + 17, 15, green);
    for (int i = 0; i < 2; ++i) {
      const int height = 4 + std::min(16, level * (i + 2) / 13) +
                         ((pulse + i) % 2) * 2;
      const int x = i == 0 ? cx - 19 : cx + 18;
      canvas.drawFastVLine(x, cy - height / 2, height, green);
    }
  } else if (voice.stage == VoiceStage::Uploading) {
    const int phase = static_cast<int>(now / 125 % 8);
    const int radius = 9 + (phase < 4 ? phase : 7 - phase) * 2;
    const uint16_t star = rgb(120 + phase * 9, 215, 244);
    canvas.drawFastVLine(cx, cy - radius, radius * 2 + 1, star);
    canvas.drawFastHLine(cx - radius, cy, radius * 2 + 1, star);
    canvas.fillCircle(cx, cy, 3, rgb(226, 251, 255));
    const uint16_t spark = rgb(112, 176, 197);
    canvas.drawFastVLine(cx - 21, cy - 17, 7, spark);
    canvas.drawFastHLine(cx - 24, cy - 14, 7, spark);
    canvas.drawFastVLine(cx + 20, cy + 11, 7, spark);
    canvas.drawFastHLine(cx + 17, cy + 14, 7, spark);
  } else if (voice.stage == VoiceStage::Playing) {
    const uint16_t outline = rgb(98, 217, 226);
    const uint16_t eyes = rgb(170, 251, 233);
    drawRobot(canvas, cx, cy, outline, eyes);
    const int mouthHeight = 2 + static_cast<int>(voice.speakerLevel) * 11 / 100;
    canvas.fillRoundRect(cx - 11, cy + 8 - mouthHeight / 2,
                         22, mouthHeight, 2, eyes);
  } else if (voice.stage == VoiceStage::Done) {
    const uint16_t green = rgb(105, 230, 157);
    const uint32_t elapsed = now - voice.stageStartedMs;
    drawRobot(canvas, cx, cy, rgb(98, 217, 226), green);
    if (elapsed >= 180) {
      const int progress = elapsed >= 400 ? 100
                          : static_cast<int>((elapsed - 180) * 100 / 220);
      const int x = cx - 11 + progress * 7 / 100;
      const int y = cy + 9 + progress * 5 / 100;
      canvas.drawLine(cx - 11, cy + 9, x, y, green);
      canvas.drawLine(cx - 11, cy + 10, x, y + 1, green);
    }
    if (elapsed >= 400) {
      const int progress = elapsed >= 700 ? 100
                          : static_cast<int>((elapsed - 400) * 100 / 300);
      const int x = cx - 4 + progress * 15 / 100;
      const int y = cy + 14 - progress * 13 / 100;
      canvas.drawLine(cx - 4, cy + 14, x, y, green);
      canvas.drawLine(cx - 4, cy + 15, x, y + 1, green);
    }
    if (elapsed >= 700 && elapsed < 1000) {
      const uint16_t spark = rgb(179, 250, 213);
      canvas.drawFastHLine(cx - 25, cy - 12, 5, spark);
      canvas.drawFastVLine(cx + 23, cy + 9, 5, spark);
    }
  }
}

void meter(GFXcanvas16 &canvas, int y, const char *label, unsigned percent) {
  constexpr int left = 48, width = 178;
  canvas.setTextColor(rgb(143, 179, 187));
  canvas.setCursor(14, y);
  canvas.print(label);
  canvas.fillRect(left, y, width, 8, rgb(35, 79, 91));
  const int filled = width * std::min(percent, 100u) / 100;
  if (filled) canvas.fillRect(left, y, filled, 8, rgb(82, 211, 221));
}
}

void VoicePage::draw(GFXcanvas16 &canvas, uint32_t now, const VoiceStatus &voice) {
  const auto microphone = Microphone::status();
  const bool recording = voice.stage == VoiceStage::Recording;
  const bool playing = voice.stage == VoiceStage::Playing;
  canvas.fillScreen(0);
  canvas.setTextWrap(false);
  canvas.setTextColor(rgb(82, 211, 221));
  canvas.setTextSize(3);
  canvas.setCursor(14, 14);
  canvas.print("VOICE AI");

  canvas.setTextSize(1);
  canvas.setTextColor(voice.stage == VoiceStage::Error ? rgb(255, 166, 132)
                    : voice.stage == VoiceStage::Disabled ? rgb(143, 179, 187)
                    : rgb(82, 211, 221));
  canvas.setCursor(14, 65);
  constexpr int lineChars = 21;
  char line[lineChars + 1];
  const int messageLength = snprintf(line, sizeof(line), "%s", voice.message);
  canvas.print(line);
  if (messageLength > lineChars) {
    canvas.setCursor(14, 79);
    canvas.print(voice.message + lineChars);
  } else if (voice.httpStatus) {
    snprintf(line, sizeof(line), "HTTP %u", static_cast<unsigned>(voice.httpStatus));
    canvas.setCursor(14, 79);
    canvas.print(line);
  }

  drawAnimation(canvas, now, voice, microphone);
  meter(canvas, 131, "REC", recording ? voice.recordedMs * 100u / VoiceFormat::MAX_RECORD_MS : 0);
  meter(canvas, 155, "MIC", recording && microphone.receiving ? microphone.level : 0);
  meter(canvas, 179, "SPK", playing ? voice.speakerLevel : 0);
  canvas.drawFastHLine(14, 207, 212, rgb(35, 79, 91));
  canvas.setTextColor(rgb(230, 244, 246));
  canvas.setCursor(14, 219);
  const char *hint = voice.stage == VoiceStage::Disabled ? "HOLD SW1: HOME"
                   : voice.stage == VoiceStage::Cancelling ? "PLEASE WAIT"
                   : recording ? "RELEASE SW2: SEND"
                   : playing || voice.stage == VoiceStage::Uploading ? "TAP SW2: STOP"
                   : "HOLD SW2: TALK  SW1: HOME";
  canvas.print(hint);
}
