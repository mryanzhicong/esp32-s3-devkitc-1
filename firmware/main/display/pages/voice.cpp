#include "display/pages/pages.h"
// ---------- 按住说话的 AI 页面 ----------
namespace AiScreen {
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
  const int cx = 191, cy = 134;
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
      const int height = 4 + min(16, level * (i + 2) / 13) +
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

void draw(GFXcanvas16 &canvas, uint32_t now, const VoiceStatus &voice,
          const MicrophoneStatus &microphone) {
  const uint16_t accent = rgb(82, 211, 221);
  const uint16_t text = rgb(230, 244, 246);
  const uint16_t muted = rgb(143, 179, 187);
  const uint16_t rule = rgb(35, 79, 91);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  canvas.setTextColor(accent);
  canvas.setTextSize(2);
  canvas.setCursor(12, 48);
  canvas.print("VOICE AI");
  canvas.drawFastHLine(12, 77, 216, rule);

  canvas.fillRoundRect(12, 95, 216, 75, 7, rgb(15, 43, 57));
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(25, 105);
  canvas.print("VOICE SESSION");
  canvas.setTextColor(voice.stage == VoiceStage::Error ? rgb(255, 166, 132)
                     : voice.stage == VoiceStage::Disabled ? muted : accent);
  canvas.setTextSize(2);
  canvas.setCursor(25, 128);
  canvas.print(voice.message);
  if (voice.httpStatus) {
    char code[12];
    snprintf(code, sizeof(code), "HTTP %u",
             static_cast<unsigned>(voice.httpStatus));
    canvas.setTextSize(1);
    canvas.setCursor(25, 151);
    canvas.print(code);
  }
  drawAnimation(canvas, now, voice, microphone);

  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(13, 187);
  canvas.print("RECORDING LIMIT  15 SEC");
  canvas.fillRoundRect(13, 202, 214, 7, 3, rule);
  if (voice.stage == VoiceStage::Recording) {
    const int width = min(214, static_cast<int>(voice.recordedMs) * 214 / 15000);
    if (width) canvas.fillRoundRect(13, 202, width, 7, 3, accent);
  }
  canvas.setCursor(13, 222);
  canvas.print("MIC INPUT");
  canvas.fillRoundRect(13, 237, 214, 7, 3, rule);
  if (voice.stage == VoiceStage::Recording && microphone.receiving) {
    const int width = static_cast<int>(microphone.level) * 214 / 100;
    if (width) canvas.fillRoundRect(13, 237, width, 7, 3, accent);
  }
  canvas.setCursor(13, 257);
  canvas.print("SPEAKER LEVEL");
  canvas.fillRoundRect(13, 272, 214, 7, 3, rule);
  if (voice.stage == VoiceStage::Playing) {
    const int width = static_cast<int>(voice.speakerLevel) * 214 / 100;
    if (width) canvas.fillRoundRect(13, 272, width, 7, 3, accent);
  }
  canvas.drawFastHLine(12, 290, 216, rule);
  canvas.setTextColor(text);
  canvas.setCursor(13, 301);
  const char *hint = voice.stage == VoiceStage::Disabled ? "AI VOICE OFF"
                   : voice.stage == VoiceStage::Playing ? "CLICK: STOP"
                   : voice.stage == VoiceStage::Cancelling ? "PLEASE WAIT"
                   : "HOLD: TALK  RELEASE: SEND";
  canvas.print(hint);
}
}
