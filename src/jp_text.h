#pragma once

// UTF-8 text in PixelMplus 12 (jp_font.h): the ROM list's names with
// Japanese in them. A glyph is 14 rows (kanji in the top 12); half-width
// ones 6 px wide, full-width 12. A character the font lacks shows as a box.

#include <TFT_eSPI.h>
#include <stdint.h>
#include <stdlib.h>

#include "jp_font.h"

namespace yomogame {
namespace jp_text {

// Whether s has anything past ASCII (then it's drawn here).
inline bool needed(const char* s) {
  for (; *s; s++)
    if ((uint8_t)*s >= 0x80) return true;
  return false;
}

// The code point at p, p moved past it (a broken sequence: one byte, U+FFFD).
inline uint32_t next(const char*& p) {
  uint8_t c = (uint8_t)*p++;
  if (c < 0x80) return c;
  int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
  if (n < 0) return 0xFFFD;
  uint32_t cp = c & (0x3F >> n);
  for (int i = 0; i < n; i++) {
    uint8_t d = (uint8_t)*p;
    if ((d & 0xC0) != 0x80) return 0xFFFD;
    cp = cp << 6 | (d & 0x3F);
    p++;
  }
  return cp;
}

// The glyph of cp and its width (null: not in the font, 12 wide).
inline const uint8_t* glyph(uint32_t cp, int& w) {
  auto find = [cp](const uint16_t* codes, int n) -> int {
    if (cp > 0xFFFF) return -1;
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
      int mid = (lo + hi) / 2;
      if (codes[mid] == cp) return mid;
      if (codes[mid] < cp) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
  };
  int i = find(kJpHalfCodes, kJpHalfCount);
  if (i >= 0) { w = 6; return kJpHalfGlyphs[i]; }
  i = find(kJpFullCodes, kJpFullCount);
  w = 12;
  return i >= 0 ? kJpFullGlyphs[i] : nullptr;
}

inline int width(const char* s) {
  int w = 0, gw;
  while (*s) { glyph(next(s), gw); w += gw; }
  return w;
}

// s with its top left at (x, y), in fg, each pixel scale x scale (the
// background left as it is).
inline void draw(TFT_eSPI& g, const char* s, int x, int y, uint16_t fg, int scale = 1) {
  while (*s) {
    int w;
    const uint8_t* gl = glyph(next(s), w);
    if (!gl) {
      g.drawRect(x + scale, y + scale, (w - 2) * scale, 10 * scale, fg);
    } else {
      for (int r = 0; r < kJpFontH; r++) {
        int run = -1;   // where the row's current run of set pixels began
        for (int c = 0; c <= w; c++) {
          int bit = r * w + c;
          bool on = c < w && (gl[bit >> 3] & (0x80 >> (bit & 7)));
          if (on && run < 0) run = c;
          if (!on && run >= 0) { g.fillRect(x + run * scale, y + r * scale, (c - run) * scale, scale, fg); run = -1; }
        }
      }
    }
    x += w * scale;
  }
}

}  // namespace jp_text
}  // namespace yomogame
