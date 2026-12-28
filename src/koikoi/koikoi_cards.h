#pragma once

// KOIKOI's cards: their pictures (koikoi_art.h, made by tools/koikoi_art.py
// from a picture of the 48 cards) at the two sizes the game uses, 27x40
// and 18x27; another size (a card moving between the two) takes the
// nearer one's pixels, scaled. The backs are drawn.

#include <TFT_eSPI.h>

#include "../menu_ui.h"
#include "koikoi_art.h"
#include "koikoi_rules.h"

namespace yomogame {
namespace koikoi {
namespace cards {

constexpr int kArtW = 27, kArtH = 40, kMiniW = 18, kMiniH = 27;
constexpr uint32_t kEdge = 0x111111;

// src (sw x sh RGB565) into the sprite at (x, y), w x h (nearest pixel),
// written straight into its buffer (which holds colors byte-swapped).
inline void blit(TFT_eSprite& g, const uint16_t* src, int sw, int sh, int x, int y, int w, int h) {
  uint16_t* buf = (uint16_t*)g.getPointer();
  if (!buf || w <= 0 || h <= 0) return;
  int W = g.width(), H = g.height();
  for (int j = 0; j < h; j++) {
    int yy = y + j;
    if (yy < 0 || yy >= H) continue;
    const uint16_t* row = src + (j * sh / h) * sw;
    uint16_t* out = buf + yy * W;
    for (int i = 0; i < w; i++) {
      int xx = x + i;
      if (xx < 0 || xx >= W) continue;
      uint16_t c = row[i * sw / w];
      out[xx] = (uint16_t)((c >> 8) | (c << 8));
    }
  }
}

// A card's face at (x, y), w x h, a thin dark edge round it.
inline void draw(TFT_eSprite& g, int c, int x, int y, int w, int h) {
  bool big = w * 2 >= kArtW + kMiniW;
  if (big) blit(g, kCardArt[c], kArtW, kArtH, x, y, w, h);
  else blit(g, kCardMini[c], kMiniW, kMiniH, x, y, w, h);
  g.drawRect(x, y, w, h, ui::rgb(kEdge));
}

// The back: dark red, a darker panel.
inline void back(TFT_eSPI& g, int x, int y, int w, int h) {
  int r = max(1, w / 10);
  g.fillRoundRect(x, y, w, h, r, ui::rgb(0x8a2a22));
  g.fillRect(x + w / 5, y + h / 7, w - 2 * (w / 5), h - 2 * (h / 7), ui::rgb(0x5e1a15));
  g.drawRoundRect(x, y, w, h, r, ui::rgb(kEdge));
}

}  // namespace cards
}  // namespace koikoi
}  // namespace yomogame
