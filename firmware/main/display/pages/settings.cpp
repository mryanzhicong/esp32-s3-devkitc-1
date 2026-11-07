#include "display/pages/pages.h"
// ---------- 设置菜单 ----------
namespace SettingsMenu {
using namespace UiTheme;

int rowTop(uint8_t index) {
  constexpr int tops[] = {70, 105, 163, 198, 233, 268, 326, 361,
                          419, 454, 489, 547, 582};
  return index < 13 ? tops[index] : tops[0];
}

void draw(GFXcanvas16 &canvas, uint8_t indoorStyle, uint8_t theme,
          const WifiStatus &wifi, uint8_t selection, uint16_t scrollOffset,
          bool soundEnabled,
          uint8_t soundVolume,
          bool voiceEnabled, bool voiceStopping,
          bool reverseKnob, bool rotated180, uint8_t screenTimeout,
          bool lightEnabled, uint8_t lightColor, uint8_t lightBrightness,
          bool selecting, bool editing) {
  const uint16_t background = rgb(10, 27, 35);
  const uint16_t card = rgb(16, 43, 54);
  const uint16_t text = rgb(234, 247, 247);
  const uint16_t muted = rgb(156, 193, 197);
  const uint16_t accent = rgb(77, 211, 212);
  const uint16_t editAccent = rgb(155, 247, 231);
  const uint16_t darkInk = rgb(9, 37, 45);
  const char *const themes[] = {"DARK", "LIGHT", "AMBER"};
  const char *const labels[] = {"Wi-Fi", "AI Voice", "Layout", "Theme", "Screen off", "Rotation",
                                "Volume", "Mute",
                                "Light", "Color", "Brightness",
                                "Knob dir", "Back"};
  canvas.fillScreen(background);
  canvas.setTextWrap(false);
  const char *const groups[] = {"01  NETWORK", "02  DISPLAY", "03  SOUND",
                                "04  LIGHTS", "05  CONTROL"};
  const int groupY[] = {57, 150, 313, 406, 534};
  canvas.setTextSize(1);
  canvas.setTextColor(rgb(85, 173, 186));
  for (int i = 0; i < 5; ++i) {
    const int y = groupY[i] - scrollOffset;
    if (y < 50 || y >= 289) continue;
    canvas.setCursor(11, y);
    canvas.print(groups[i]);
  }
  for (uint8_t i = 0; i < 13; ++i) {
    const int top = rowTop(i) - scrollOffset;
    if (top >= 297 || top + 30 <= 49) continue;
    const bool selected = selecting && i == selection;
    canvas.fillRoundRect(8, top, 224, 30, 4,
                         selected ? (editing ? editAccent : accent) : card);
    if (selected) canvas.fillRect(8, top + 5, 4, 20, rgb(188, 255, 244));
    canvas.setTextSize(2);
    canvas.setTextColor(selected ? darkInk : text);
    canvas.setCursor(18, top + 7);
    canvas.print(labels[i]);
    char value[16] = {};
    if (i == 0) {
      if (!wifi.enabled) snprintf(value, sizeof(value), "OFF");
      else if (!wifi.connected) snprintf(value, sizeof(value), "OFFLINE");
      else if (!wifi.ssid[0]) snprintf(value, sizeof(value), "--");
      else {
        const auto *name = reinterpret_cast<const unsigned char *>(wifi.ssid);
        uint8_t length = 0;
        while (*name && length < 8) {
          // Native font is ASCII; count a UTF-8 character as one placeholder.
          value[length++] = *name >= 32 && *name < 127 ? *name : '?';
          ++name;
          while ((*name & 0xc0) == 0x80) ++name;
        }
        if (*name) memcpy(value + length, "...", 4);
        else value[length] = 0;
      }
    }
    else if (i == 1) {
      if (!wifi.enabled) snprintf(value, sizeof(value), "NO WIFI");
      else if (voiceStopping) snprintf(value, sizeof(value), "STOPPING");
      else snprintf(value, sizeof(value), "%s", voiceEnabled ? "ON" : "OFF");
    }
    else if (i == 2) snprintf(value, sizeof(value), "%02u",
                         static_cast<unsigned>(indoorStyle + 1));
    else if (i == 3) snprintf(value, sizeof(value), "%s", themes[theme]);
    else if (i == 4) snprintf(value, sizeof(value), "%s", Settings::SCREEN_TIMEOUT_NAMES[screenTimeout]);
    else if (i == 5) snprintf(value, sizeof(value), "%s", rotated180 ? "180" : "0");
    else if (i == 6) snprintf(value, sizeof(value), "%u%%",
                              static_cast<unsigned>(soundVolume));
    else if (i == 7) snprintf(value, sizeof(value), "%s", soundEnabled ? "OFF" : "ON");
    else if (i == 8) snprintf(value, sizeof(value), "%s", lightEnabled ? "ON" : "OFF");
    else if (i == 9) snprintf(value, sizeof(value), "%s", RgbLight::colorName(lightColor));
    else if (i == 10) snprintf(value, sizeof(value), "%u%%",
                               static_cast<unsigned>(lightBrightness));
    else if (i == 11) snprintf(value, sizeof(value), "%s", reverseKnob ? "REV" : "NORM");
    else snprintf(value, sizeof(value), ">");
    if (value[0]) {
      canvas.setTextColor(selected ? darkInk : rgb(176, 243, 235));
      canvas.setCursor(222 - 12 * static_cast<int>(strlen(value)), top + 7);
      canvas.print(value);
    }
  }
  // 内容可连续滚动；固定的标题与操作栏覆盖滚出可视区的卡片。
  canvas.fillRect(0, 0, 240, 49, background);
  canvas.setTextColor(accent);
  canvas.setTextSize(2);
  canvas.setCursor(11, 9);
  canvas.print("SETTINGS");
  canvas.setTextSize(1);
  canvas.setTextColor(rgb(138, 175, 183));
  canvas.setCursor(11, 31);
  canvas.print(editing ? "EDIT SELECTED VALUE" : "DEVICE PREFERENCES");
  canvas.drawRect(181, 9, 49, 20, rgb(70, 157, 170));
  canvas.setTextColor(rgb(163, 233, 230));
  canvas.setCursor(185, 15);
  char counter[9];
  if (selecting)
    snprintf(counter, sizeof(counter), "%02u / 13",
             static_cast<unsigned>(selection + 1));
  else
    snprintf(counter, sizeof(counter), "-- / 13");
  canvas.print(counter);
  canvas.drawFastHLine(9, 48, 222, rgb(40, 81, 91));
  canvas.fillRect(0, 297, 240, 23, background);
  canvas.drawFastHLine(9, 297, 222, rgb(40, 81, 91));
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(11, 304);
  canvas.print(editing ? "TURN: CHANGE" : selecting ? "TURN: MOVE" : "TURN: PAGE");
  canvas.setCursor(138, 304);
  canvas.print(editing ? "CLICK: SAVE" : selecting ? "CLICK: EDIT" : "CLICK: SELECT");
}

}

namespace WifiScreen {
void draw(GFXcanvas16 &canvas) {
  using namespace UiTheme;
  const auto &screen = WifiManager::screen();
  canvas.fillScreen(STATUS_BG); canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, screen.title);
  auto ascii = [](char *out, size_t size, const char *in) {
    size_t i = 0; for (; i + 1 < size && in[i]; ++i) {
      const unsigned char ch = in[i]; out[i] = ch >= 32 && ch < 127 ? ch : '?';
    }
    out[i] = 0;
  };
  char value[48];
  ascii(value, 36, screen.message);
  StatusScreen::resourceText(canvas, value, 12, 88, rgb(146, 180, 190));
  if (!screen.count) StatusScreen::resourceText(canvas, "NO NETWORKS / HOLD: BACK", 12, 122, rgb(146, 180, 190));
  const uint8_t first = screen.selected >= 7 ? screen.selected - 6 : 0;
  for (uint8_t row = 0; row < 7 && first + row < screen.count; ++row) {
    const uint8_t index = first + row;
    const int y = 111 + row * 25;
    const bool selected = index == screen.selected;
    canvas.fillRoundRect(10, y, 220, 22, 4, selected ? rgb(77, 211, 212) : rgb(15, 37, 48));
    ascii(value, 35, screen.rows[index]);
    StatusScreen::resourceText(canvas, value, 16, y + 7, selected ? rgb(9, 37, 45) : rgb(230, 246, 248));
  }
  canvas.drawFastHLine(11, 297, 218, rgb(44, 82, 94));
  StatusScreen::resourceText(canvas, "TURN:SELECT CLICK:OPEN HOLD:BACK", 11, 309, rgb(146, 180, 190));
}
}
