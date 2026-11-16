#include "display/canvas.h"
#include "display/fonts/font5x7.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

GFXcanvas16::GFXcanvas16(int16_t w, int16_t h) : width_(w), height_(h) {}
GFXcanvas16::~GFXcanvas16() { release(); }
void GFXcanvas16::release() { heap_caps_free(buffer_); buffer_ = nullptr; }
bool GFXcanvas16::allocate() {
  if (buffer_) return true;
  const size_t bytes = size_t(width_) * height_ * sizeof(uint16_t);
  buffer_ = static_cast<uint16_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buffer_) buffer_ = static_cast<uint16_t *>(heap_caps_malloc(bytes, MALLOC_CAP_8BIT));
  return buffer_ != nullptr;
}
void GFXcanvas16::drawPixel(int16_t x, int16_t y, uint16_t c) {
  if (buffer_ && x >= 0 && y >= 0 && x < width_ && y < height_)
    buffer_[size_t(y) * width_ + x] = c;
}
void GFXcanvas16::fillScreen(uint16_t c) { fillRect(0, 0, width_, height_, c); }
void GFXcanvas16::drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) { fillRect(x, y, w, 1, c); }
void GFXcanvas16::drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) { fillRect(x, y, 1, h, c); }
void GFXcanvas16::fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) {
  if (!buffer_ || w <= 0 || h <= 0) return;
  int x0 = std::max<int>(0, x), y0 = std::max<int>(0, y);
  int x1 = std::min<int>(width_, int(x) + w), y1 = std::min<int>(height_, int(y) + h);
  if (x0 >= x1 || y0 >= y1) return;
  for (int yy = y0; yy < y1; ++yy)
    std::fill(buffer_ + size_t(yy) * width_ + x0, buffer_ + size_t(yy) * width_ + x1, c);
}
void GFXcanvas16::drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t c) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, err = dx + dy;
  for (;;) {
    drawPixel(x0, y0, c);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}
void GFXcanvas16::drawRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) {
  drawFastHLine(x, y, w, c); drawFastHLine(x, y + h - 1, w, c);
  drawFastVLine(x, y, h, c); drawFastVLine(x + w - 1, y, h, c);
}
void GFXcanvas16::drawCircle(int16_t x, int16_t y, int16_t r, uint16_t c) {
  if (r < 0) return;
  int xx = 0, yy = r, d = 1 - r;
  while (yy >= xx) {
    drawPixel(x+xx,y+yy,c); drawPixel(x-xx,y+yy,c); drawPixel(x+xx,y-yy,c); drawPixel(x-xx,y-yy,c);
    drawPixel(x+yy,y+xx,c); drawPixel(x-yy,y+xx,c); drawPixel(x+yy,y-xx,c); drawPixel(x-yy,y-xx,c);
    ++xx; if (d < 0) d += 2*xx+1; else { --yy; d += 2*(xx-yy)+1; }
  }
}
void GFXcanvas16::fillCircle(int16_t x, int16_t y, int16_t r, uint16_t c) {
  if (r < 0) return;
  for (int yy = -r; yy <= r; ++yy) {
    int xx = 0; while ((xx+1)*(xx+1) + yy*yy <= r*r) ++xx;
    drawFastHLine(x-xx, y+yy, 2*xx+1, c);
  }
}
void GFXcanvas16::drawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) {
  if (w <= 0 || h <= 0) return;
  r = std::max<int16_t>(0, std::min<int16_t>(r, std::min(w,h)/2));
  drawFastHLine(x+r,y,w-2*r,c); drawFastHLine(x+r,y+h-1,w-2*r,c);
  drawFastVLine(x,y+r,h-2*r,c); drawFastVLine(x+w-1,y+r,h-2*r,c);
  int xx=0, yy=r, d=1-r;
  while (yy>=xx) {
    for (int sx : {-1,1}) for (int sy : {-1,1}) {
      int cx = sx<0 ? x+r : x+w-r-1, cy=sy<0 ? y+r : y+h-r-1;
      drawPixel(cx+sx*xx,cy+sy*yy,c); drawPixel(cx+sx*yy,cy+sy*xx,c);
    }
    ++xx; if(d<0)d+=2*xx+1;else{--yy;d+=2*(xx-yy)+1;}
  }
}
void GFXcanvas16::fillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) {
  if (w <= 0 || h <= 0) return;
  r = std::max<int16_t>(0, std::min<int16_t>(r, std::min(w,h)/2));
  // Fill the full-width middle band; otherwise both straight sides are missing.
  fillRect(x,y+r,w,h-2*r,c);
  for (int yy=0; yy<r; ++yy) {
    int dx=0; while ((dx+1)*(dx+1)+(r-yy-1)*(r-yy-1)<=r*r) ++dx;
    drawFastHLine(x+r-dx,y+yy,w-2*r+2*dx,c);
    drawFastHLine(x+r-dx,y+h-yy-1,w-2*r+2*dx,c);
  }
}
void GFXcanvas16::fillTriangle(int16_t x0,int16_t y0,int16_t x1,int16_t y1,int16_t x2,int16_t y2,uint16_t c) {
  int minx=std::max(0,std::min({int(x0),int(x1),int(x2)}));
  int maxx=std::min(int(width_)-1,std::max({int(x0),int(x1),int(x2)}));
  int miny=std::max(0,std::min({int(y0),int(y1),int(y2)}));
  int maxy=std::min(int(height_)-1,std::max({int(y0),int(y1),int(y2)}));
  int area=(x1-x0)*(y2-y0)-(y1-y0)*(x2-x0);
  if(!area){drawLine(x0,y0,x1,y1,c);drawLine(x1,y1,x2,y2,c);return;}
  for(int y=miny;y<=maxy;++y)for(int x=minx;x<=maxx;++x){
    int a=(x1-x0)*(y-y0)-(y1-y0)*(x-x0);
    int b=(x2-x1)*(y-y1)-(y2-y1)*(x-x1);
    int d=(x0-x2)*(y-y2)-(y0-y2)*(x-x2);
    if((a>=0&&b>=0&&d>=0)||(a<=0&&b<=0&&d<=0))drawPixel(x,y,c);
  }
}
void GFXcanvas16::glyph(unsigned char c) {
  if (c == '\n') { cursor_x_=0; cursor_y_+=8*size_; return; }
  if (c == '\r') return;
  if (wrap_ && cursor_x_+6*size_>width_) { cursor_x_=0; cursor_y_+=8*size_; }
  for(int col=0;col<5;++col){uint8_t bits=FONT5X7[size_t(c)*5+col];
    for(int row=0;row<8;++row)if(bits&(1u<<row))
      fillRect(cursor_x_+col*size_,cursor_y_+row*size_,size_,size_,text_color_);
  }
  cursor_x_+=6*size_;
}
void GFXcanvas16::print(const char *s){if(s)while(*s)glyph(static_cast<unsigned char>(*s++));}
void GFXcanvas16::print(char c){glyph(static_cast<unsigned char>(c));}
void GFXcanvas16::print(int n){char b[24];snprintf(b,sizeof b,"%d",n);print(b);}
