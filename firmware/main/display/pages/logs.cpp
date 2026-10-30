#include "display/pages/pages.h"
// ---------- 单个设备的最近事件 ----------
namespace DeviceLogScreen {
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, DeviceKind device, uint8_t offset) {
  const char *const names[] = {"WI-FI", "CLOCK / NTP", "SHT41", "MICROPHONE"};
  const uint8_t index = static_cast<uint8_t>(device);
  if (index >= static_cast<uint8_t>(DeviceKind::COUNT)) return;
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  const uint16_t card = rgb(15, 37, 48);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  canvas.setTextSize(2);
  canvas.setTextColor(text);
  canvas.setCursor(12, 35);
  canvas.print(names[index]);
  canvas.drawFastHLine(12, 60, 216, accent);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(14, 68);
  canvas.print("RECENT EVENTS  ");
  canvas.print(DeviceLogs::count(device));
  const uint8_t count = DeviceLogs::count(device);
  for (uint8_t row = 0; row < 7 && offset + row < count; ++row) {
    DeviceLogEntry entry;
    if (!DeviceLogs::newest(device, offset + row, entry)) break;
    const int top = 84 + row * 30;
    canvas.fillRoundRect(10, top, 220, 27, 3, card);
    canvas.setTextColor(accent);
    canvas.setCursor(16, top + 2);
    canvas.print(entry.time);
    canvas.setTextColor(text);
    canvas.setCursor(16, top + 14);
    canvas.print(entry.message);
  }
  canvas.setTextColor(muted);
  canvas.setCursor(14, 302);
  canvas.print("TURN: HISTORY  CLICK: BACK");
}
}
