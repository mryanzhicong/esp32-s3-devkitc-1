#pragma once
#include <stddef.h>
#include <stdint.h>

// Minimal, standalone RGB565 canvas. Its 5x7 glyph and primitive geometry
// preserve the existing UI layout using the ESP-IDF runtime.
class GFXcanvas16 {
 public:
  GFXcanvas16(int16_t width, int16_t height);
  ~GFXcanvas16();
  GFXcanvas16(const GFXcanvas16 &) = delete;
  GFXcanvas16 &operator=(const GFXcanvas16 &) = delete;
  bool allocate();
  void release();
  uint16_t *getBuffer() const { return buffer_; }
  void fillScreen(uint16_t color);
  void drawPixel(int16_t x, int16_t y, uint16_t color);
  void drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color);
  void drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t color);
  void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t color);
  void drawRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
  void drawCircle(int16_t x, int16_t y, int16_t r, uint16_t color);
  void fillCircle(int16_t x, int16_t y, int16_t r, uint16_t color);
  void drawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t color);
  void fillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t color);
  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                    int16_t x2, int16_t y2, uint16_t color);
  void setTextWrap(bool wrap) { wrap_ = wrap; }
  void setTextSize(uint8_t size) { size_ = size ? size : 1; }
  void setTextColor(uint16_t color) { text_color_ = color; }
  void setCursor(int16_t x, int16_t y) { cursor_x_ = x; cursor_y_ = y; }
  int16_t getCursorX() const { return cursor_x_; }
  void print(const char *s);
  void print(char c);
  void print(int n);
 private:
  void glyph(unsigned char c);
  int16_t width_, height_, cursor_x_ = 0, cursor_y_ = 0;
  uint8_t size_ = 1;
  uint16_t text_color_ = 0xffff;
  uint16_t *buffer_ = nullptr;
  bool wrap_ = true;
};
