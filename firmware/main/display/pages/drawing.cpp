#include "display/pages/pages.h"
// ---------- 绘图辅助 ----------
namespace UiDrawing {
using namespace UiTheme;
void pageHeader(GFXcanvas16 &canvas, const char *title) {
  canvas.setTextSize(2);
  canvas.setTextColor(rgb(82, 211, 221));
  canvas.setCursor(12, 48);
  canvas.print(title);
  canvas.drawFastHLine(12, 77, 216, rgb(35, 79, 91));
}
void textAt(GFXcanvas16 &canvas, const char *text, int x, int y, uint8_t size, uint16_t color) {
  canvas.setTextSize(size);
  canvas.setTextColor(color);
  canvas.setCursor(x - int(strlen(text)) * 3 * size, y);
  canvas.print(text);
}

void radialLine(GFXcanvas16 &canvas, int cx, int cy, float degrees, int inner, int outer, uint16_t color) {
  const float a = degrees * kPi / 180.0f;
  canvas.drawLine(cx + lroundf(cosf(a) * inner), cy + lroundf(sinf(a) * inner),
                cx + lroundf(cosf(a) * outer), cy + lroundf(sinf(a) * outer), color);
}

void colorArc(GFXcanvas16 &canvas, int cx, int cy, int radius, int width, float start, float end, uint16_t color) {
  for (float a = start; a <= end; a += 0.7f) {
    radialLine(canvas, cx, cy, a, radius - width, radius, color);
  }
}

void needle(GFXcanvas16 &canvas, int cx, int cy, float angle, int length, int width) {
  const float a = angle * kPi / 180.0f;
  const float dx = cosf(a), dy = sinf(a);
  const int tipX = cx + lroundf(dx * length), tipY = cy + lroundf(dy * length);
  const int leftX = cx - lroundf(dy * width), leftY = cy + lroundf(dx * width);
  const int rightX = cx + lroundf(dy * width), rightY = cy - lroundf(dx * width);
  // 扁平指针，不绘制投影或金属反光。
  canvas.fillTriangle(tipX, tipY, leftX, leftY, rightX, rightY, INK);
  radialLine(canvas, cx, cy, angle + 180, 0, length / 5, INK);
  canvas.fillCircle(cx, cy, width + 2, INK);
  canvas.fillCircle(cx, cy, width - 1, rgb(225, 232, 228));
}


}
