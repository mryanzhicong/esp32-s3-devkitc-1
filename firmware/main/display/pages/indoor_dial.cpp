#include "display/pages/pages.h"
// ---------- 机械温湿度仪表 ----------
namespace InstrumentDashboard {
using namespace UiDrawing;
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, const IndoorReading &reading) {
  // 刻度数字与刻度线比原来的 INK 深约 20%，指针仍使用原色。
  const uint16_t scaleInk = rgb(13, 29, 26);
  const float temperature = reading.temperature;
  const float humidity = reading.humidity;
  const bool valid = reading.valid;
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "INDOOR");

  const int cx = 120, cy = 181;
  canvas.fillCircle(cx, cy + 3, 87, rgb(1, 8, 12));
  // 恢复原来的金属同心边框，表盘内部保持均匀纯色。
  for (int r = 86; r >= 78; --r) {
    const int shade = r >= 84 ? 165 + (86 - r) * 20
                    : r >= 80 ? 222 - (84 - r) * 12 : 92;
    canvas.drawCircle(cx, cy, r, rgb(shade - 12, shade, shade + 4));
  }
  canvas.fillCircle(cx, cy, 77, rgb(40, 57, 62));
  canvas.drawCircle(cx, cy, 76, rgb(89, 114, 121));
  canvas.fillCircle(cx, cy, 74, rgb(225, 232, 228));

  // 大表盘：每 10°C 分成 5 格，即每小格 2°C。
  colorArc(canvas, cx, cy, 54, 5, 135, 300, rgb(13, 134, 196));
  colorArc(canvas, cx, cy, 54, 5, 300, 321, rgb(67, 159, 107));
  colorArc(canvas, cx, cy, 54, 5, 321, 405, rgb(216, 69, 43));
  for (int i = 0; i <= 25; ++i) {
    const float a = 135 + i * 270.0f / 25;
    radialLine(canvas, cx, cy, a, i % 5 == 0 ? 57 : 60, 65, scaleInk);
  }
  // 每个数值标记都与一条长刻度对齐。
  constexpr int markedTemps[] = {-10, 0, 10, 20, 30, 40};
  for (const int markedTemp : markedTemps) {
    const float a = 135 + indoorTempFraction(markedTemp) * 270.0f;
    const float radians = a * kPi / 180.0f;
    char label[8];
    snprintf(label, sizeof(label), "%d", markedTemp);
    textAt(canvas, label, cx + lroundf(cosf(radians) * 72),
           cy + lroundf(sinf(radians) * 72) - 3, 1, scaleInk);
  }
  textAt(canvas, "SHT41", cx, 151, 2, rgb(48, 87, 104));
  textAt(canvas, "THERMO / HYGRO", cx, 169, 1, rgb(77, 106, 115));
  textAt(canvas, "C", 72, 244, 1, scaleInk);
  canvas.drawCircle(66, 243, 1, scaleInk);
  if (valid) {
    needle(canvas, cx, cy,
           135 + constrain(indoorTempFraction(temperature), 0.0f, 1.0f) * 270.0f,
           51, 3);
  } else {
    canvas.fillCircle(cx, cy, 5, INK);
  }

  // 下方嵌入湿度小表盘：0～100%RH。
  const int hx = 120, hy = 229;
  canvas.fillCircle(hx + 1, hy + 2, 30, rgb(87, 106, 111));
  canvas.fillCircle(hx, hy, 30, rgb(125, 148, 154));
  canvas.drawCircle(hx, hy, 29, rgb(190, 204, 199));
  canvas.drawCircle(hx, hy, 28, rgb(225, 232, 228));
  canvas.drawCircle(hx, hy, 27, rgb(160, 182, 184));
  canvas.drawCircle(hx, hy, 26, rgb(113, 139, 147));
  canvas.fillCircle(hx, hy, 25, rgb(225, 232, 228));
  colorArc(canvas, hx, hy, 19, 2, 135, 216, rgb(216, 115, 57));
  colorArc(canvas, hx, hy, 19, 2, 216, 324, rgb(67, 159, 107));
  colorArc(canvas, hx, hy, 19, 2, 324, 405, rgb(13, 134, 196));
  for (int i = 0; i <= 20; ++i) {
    const float a = 135 + i * 13.5f;
    radialLine(canvas, hx, hy, a, i % 4 == 0 ? 21 : 23, 24, scaleInk);
  }
  textAt(canvas, "0", 99, 242, 1, scaleInk);
  textAt(canvas, "50", 120, 203, 1, scaleInk);
  textAt(canvas, "100", 141, 242, 1, scaleInk);
  textAt(canvas, "%RH", hx, 239, 1, rgb(50, 79, 88));
  if (valid) {
    needle(canvas, hx, hy, 135 + constrain(humidity, 0.0f, 100.0f) * 2.7f, 16, 2);
  } else {
    textAt(canvas, "--", hx, hy - 4, 1, INK);
  }

  // 表盘下方的数字窗口显示实际读数，不受指针量程限制。
  canvas.fillRoundRect(8, 277, 108, 36, 5, rgb(18, 39, 48));
  canvas.fillRoundRect(124, 277, 108, 36, 5, rgb(18, 39, 48));
  textAt(canvas, "TEMPERATURE", 62, 281, 1, rgb(136, 165, 177));
  textAt(canvas, "HUMIDITY", 178, 281, 1, rgb(136, 165, 177));
  char value[20];
  if (valid) snprintf(value, sizeof(value), "%.1f C", temperature);
  else snprintf(value, sizeof(value), "-- C");
  textAt(canvas, value, 62, 294, 2, rgb(255, 193, 112));
  if (valid) snprintf(value, sizeof(value), "%.1f%%", humidity);
  else snprintf(value, sizeof(value), "--%%");
  textAt(canvas, value, 178, 294, 2, rgb(97, 218, 230));

}

}
