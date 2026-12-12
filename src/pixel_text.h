#pragma once

// Text in the faces of tetris/tetris_font.h (made by tools/gen_aa_font.py:
// Pixel Operator digits, a coverage level a pixel), for Tetris's and
// SameGame's numbers. y is the top of the capitals.

#include <TFT_eSPI.h>

#include "tetris/tetris_font.h"

namespace pixel_text {

inline const AAGlyph* glyph(const AAFontData& f, char c) {
  for (int i = 0; i < f.count; i++) if (f.glyphs[i].ch == c) return &f.glyphs[i];
  return nullptr;
}

inline int width(const AAFontData& f, const char* s) {
  int w = 0;
  for (; *s; s++) {
    const AAGlyph* g = glyph(f, *s);
    w += g ? g->advance : f.cap / 2;  // a character the face lacks: a space
  }
  return w;
}

// Each pixel blends fg over bg by its coverage, so the ground under the
// text must be bg.
inline void draw(TFT_eSPI& g, const AAFontData& f, const char* s, int x, int y, uint16_t fg, uint16_t bg) {
  uint16_t shade[16];
  for (int a = 0; a < 16; a++) shade[a] = g.alphaBlend(a * 17, fg, bg);
  int base = y + f.cap;
  for (; *s; s++) {
    const AAGlyph* gl = glyph(f, *s);
    if (!gl) { x += f.cap / 2; continue; }
    for (int r = 0; r < gl->h; r++)
      for (int c = 0; c < gl->w; c++) {
        int n = r * gl->w + c;
        uint8_t b = f.bits[gl->offset + n / 2];
        uint8_t a = (n & 1) ? (b & 0x0f) : (b >> 4);
        if (a) g.drawPixel(x + gl->x + c, base + gl->y + r, shade[a]);
      }
    x += gl->advance;
  }
}

}  // namespace pixel_text
