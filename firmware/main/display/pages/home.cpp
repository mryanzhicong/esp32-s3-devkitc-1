#include "display/pages/pages.h"
// ---------- HOME 时钟封面 ----------
namespace HomeScreen {
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, const ClockReading &clock, uint32_t now) {
  const uint16_t accent = rgb(82, 211, 221);
  const uint16_t text = rgb(230, 244, 246);
  const uint16_t muted = rgb(143, 179, 187);
  const uint16_t rule = rgb(35, 79, 91);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  const auto centered = [&](const char *value, int y, uint8_t size,
                            uint16_t color) {
    canvas.setTextSize(size);
    canvas.setTextColor(color);
    canvas.setCursor((240 - static_cast<int>(strlen(value)) * 6 * size) / 2, y);
    canvas.print(value);
  };
  centered("HOME", 22, 2, muted);
  canvas.drawFastHLine(38, 58, 164, rule);

  char hoursMinutes[6] = {};
  memcpy(hoursMinutes, clock.time, 5);
  canvas.setTextSize(5);
  canvas.setTextColor(text);
  canvas.setCursor(20, 103);
  canvas.print(hoursMinutes);

  canvas.drawFastVLine(184, 103, 35, rgb(60, 120, 135));
  const char seconds[] = {clock.time[6], clock.time[7], '\0'};
  canvas.setTextSize(2);
  canvas.setTextColor(accent);
  canvas.setCursor(196, 124);
  canvas.print(seconds);

  // 每秒一滴滑到当前堆积区的左边缘，从右向左堆积。
  constexpr int dropX = 20;
  constexpr int dropY = 151;
  constexpr int innerWidth = 198;
  constexpr uint32_t fallMs = 700;
  static int animatedSecond = -1;
  static uint32_t dropStartedAt = 0;
  canvas.drawRoundRect(dropX, dropY, 200, 8, 4, rule);
  int second = 0;
  if (clock.valid) {
    second = min(59, (clock.time[6] - '0') * 10 + (clock.time[7] - '0'));
    if (second != animatedSecond) {
      animatedSecond = second;
      dropStartedAt = now;
    }
    const uint32_t elapsed = now - dropStartedAt;
    const int filled = innerWidth * (second + (elapsed >= fallMs ? 1 : 0)) / 60;
    if (filled)
      canvas.fillRect(dropX + 1 + innerWidth - filled, dropY + 1,
                      filled, 6, rgb(31, 118, 135));
    if (elapsed < fallMs) {
      const int nextFilled = innerWidth * (second + 1) / 60;
      const int landingX = dropX + 1 + innerWidth - nextFilled;
      const int fallX = dropX + 1 +
                        (landingX - dropX - 1) * static_cast<int>(elapsed) / fallMs;
      canvas.fillCircle(fallX, dropY + 4, 2, accent);
    }
  } else animatedSecond = -1;

  canvas.drawFastHLine(38, 205, 164, rule);
  static const char *const months[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                       "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
  const int month = (clock.date[5] - '0') * 10 + (clock.date[6] - '0');
  if (clock.valid && clock.date[4] == '-' && clock.date[7] == '-' &&
      month >= 1 && month <= 12) {
    char dateLine[13];
    snprintf(dateLine, sizeof(dateLine), "%s %c%c %c%c%c%c",
             months[month - 1], clock.date[8], clock.date[9],
             clock.date[0], clock.date[1], clock.date[2], clock.date[3]);
    centered(dateLine, 223, 2, text);
    char weekday[sizeof(clock.weekday)];
    snprintf(weekday, sizeof(weekday), "%s", clock.weekday);
    for (char &c : weekday) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    centered(weekday, 253, 2, accent);
  } else {
    centered("DATE NOT SET", 233, 2, muted);
  }
  centered("LOCAL TIME  /  UTC+8", 303, 1, muted);
}
}
