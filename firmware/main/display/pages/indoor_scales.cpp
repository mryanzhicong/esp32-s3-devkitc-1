#include "display/pages/pages.h"
// ---------- 室内样式：横向刻度 ----------
namespace HorizontalScales {
using namespace UiTheme;
using namespace UiDrawing;

void drawScale(GFXcanvas16 &canvas, int top, const char *title,
               const char *value, float fraction, uint16_t accent,
               bool temperatureScale) {
  const uint16_t text = rgb(231, 246, 248);
  const uint16_t muted = rgb(157, 188, 197);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(12, top + 12);
  canvas.print(title);
  textAt(canvas, value, 178, top + 4, 3, text);

  const int left = 12, width = 216, trackY = top + 54;
  canvas.fillRoundRect(left, trackY, width, 8, 2, rgb(27, 55, 72));
  if (fraction >= 0.0f) {
    const int filled = lroundf(constrain(fraction, 0.0f, 1.0f) * width);
    if (filled > 0) canvas.fillRoundRect(left, trackY, filled, 8, 2, accent);
    const int markerX = left + constrain(filled, 1, width - 2);
    canvas.drawFastVLine(markerX, trackY - 7, 22, text);
  }
  for (int i = 0; i <= 25; ++i) {
    const int x = left + lroundf(i * width / 25.0f);
    canvas.drawFastVLine(x, trackY + 13, i % 5 == 0 ? 8 : 4, muted);
  }
  for (int i = 0; i <= 5; ++i) {
    char label[8];
    snprintf(label, sizeof(label), "%d",
             temperatureScale ? -10 + i * 10 : i * 20);
    const int x = left + lroundf(i * width / 5.0f);
    textAt(canvas, label, x, trackY + 28, 1, muted);
  }
}

void draw(GFXcanvas16 &canvas, const IndoorReading &reading) {
  canvas.fillScreen(SCALE_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "INDOOR");

  char temperature[16], humidity[16];
  if (reading.valid) {
    snprintf(temperature, sizeof(temperature), "%.1f C", reading.temperature);
    snprintf(humidity, sizeof(humidity), "%.1f%%", reading.humidity);
  } else {
    snprintf(temperature, sizeof(temperature), "--.- C");
    snprintf(humidity, sizeof(humidity), "--.-%%");
  }
  drawScale(canvas, 91, "TEMPERATURE", temperature,
            reading.valid ? indoorTempFraction(reading.temperature) : -1.0f,
            rgb(240, 165, 104), true);
  canvas.drawFastHLine(12, 189, 216, rgb(43, 76, 92));
  drawScale(canvas, 206, "HUMIDITY", humidity,
            reading.valid ? reading.humidity / 100.0f : -1.0f,
            rgb(99, 212, 220), false);
  canvas.setTextColor(rgb(114, 151, 164));
  canvas.setTextSize(1);
  canvas.setCursor(12, 303);
  canvas.print("INDOOR / SHT41");
}
}

// ---------- 第四页：双柱仪表 ----------
namespace VerticalMeters {
using namespace UiTheme;
using namespace UiDrawing;

void drawMeter(GFXcanvas16 &canvas, int left, const char *title,
               const char *value, const char *unit, float fraction,
               uint16_t accent, bool temperatureScale = false) {
  const int top = 95, width = 106, height = 207;
  const uint16_t muted = rgb(167, 196, 200);
  canvas.fillRoundRect(left, top, width, height, 6, rgb(14, 38, 48));
  canvas.drawRoundRect(left, top, width, height, 6, rgb(54, 84, 93));
  textAt(canvas, title, left + width / 2, top + 14, 1, muted);

  // 竖条、刻度线和数字作为一组居中。
  const int trackX = left + 24, trackY = top + 39;
  const int trackH = 132;
  canvas.fillRoundRect(trackX, trackY, 18, trackH, 8, rgb(32, 62, 72));
  const int fillHeight = lroundf(constrain(fraction, 0.0f, 1.0f) * (trackH - 6));
  if (fillHeight > 0) {
    canvas.fillRoundRect(trackX + 3, trackY + trackH - 3 - fillHeight,
                         12, fillHeight, 5, accent);
  }
  const int divisions = temperatureScale ? 25 : 10;
  for (int i = 0; i <= divisions; ++i) {
    const int y = trackY + trackH - 1 -
                  lroundf(i * (trackH - 2) / static_cast<float>(divisions));
    const bool labeled = temperatureScale ? i % 5 == 0 : i % 2 == 0;
    canvas.drawFastHLine(trackX + 25, y, labeled ? 12 : 6, muted);
    if (labeled) {
      char label[8];
      snprintf(label, sizeof(label), "%d",
               temperatureScale ? -10 + i * 2 : i * 10);
      textAt(canvas, label, trackX + 49, y - 3, 1, muted);
    }
  }
  const int valueWidth = static_cast<int>(strlen(value)) * 12;
  const int unitWidth = static_cast<int>(strlen(unit)) * 6;
  const int valueX = left + (width - valueWidth - 4 - unitWidth) / 2;
  canvas.setTextSize(2);
  canvas.setTextColor(rgb(242, 252, 251));
  canvas.setCursor(valueX, top + 183);
  canvas.print(value);
  canvas.setTextSize(1);
  canvas.setTextColor(accent);
  canvas.setCursor(valueX + valueWidth + 4, top + 189);
  canvas.print(unit);
}

void draw(GFXcanvas16 &canvas, const IndoorReading &reading) {
  canvas.fillScreen(COLUMN_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "INDOOR");
  char temperature[16], humidity[16];
  if (reading.valid) {
    snprintf(temperature, sizeof(temperature), "%.1f", reading.temperature);
    snprintf(humidity, sizeof(humidity), "%.1f", reading.humidity);
  } else {
    snprintf(temperature, sizeof(temperature), "--.-");
    snprintf(humidity, sizeof(humidity), "--.-");
  }
  drawMeter(canvas, 10, "TEMP", temperature, "C",
            reading.valid ? indoorTempFraction(reading.temperature) : 0.0f,
            rgb(255, 177, 123), true);
  drawMeter(canvas, 124, "HUMIDITY", humidity, "% RH",
            reading.valid ? reading.humidity / 100.0f : 0.0f,
            rgb(99, 216, 227));
}
}
