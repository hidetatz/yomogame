#pragma once

// The menus' look (the "YomoGame menu" design): a theme per system, the
// systems' pixel-art icons, and the ROM list the NES, GB and SNES scenes
// share. Animated parts are redrawn in small sprites, so the panel isn't
// repainted whole while a menu idles.

#include <Arduino.h>
#include <LittleFS.h>
#include <SD.h>
#include <TFT_eSPI.h>
#include <audio.h>
#include <atomic>
#include <dirent.h>
#include <string>
#include <vector>

#include "board.h"
#include "power.h"
#include "battery_badge.h"
#include "jp_text.h"
#include "koikoi/koikoi_art.h"

namespace yomogame {
namespace ui {

// 0xRRGGBB -> RGB565
constexpr uint16_t rgb(uint32_t h) {
  return (uint16_t)(((h >> 8) & 0xF800) | ((h >> 5) & 0x07E0) | ((h >> 3) & 0x001F));
}

// a over b, a weighted t/256
inline uint16_t blend(uint16_t a, uint16_t b, int t) {
  int r = (((a >> 11) & 31) * t + ((b >> 11) & 31) * (256 - t)) >> 8;
  int g = (((a >> 5) & 63) * t + ((b >> 5) & 63) * (256 - t)) >> 8;
  int bl = ((a & 31) * t + (b & 31) * (256 - t)) >> 8;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

// The game-select screen's ground: dark navy, a dot every 8px.
constexpr uint16_t kNavy = rgb(0x10131c);
constexpr uint16_t kNavyDot = rgb(0x1f2433);
constexpr uint16_t kNavyText = rgb(0x8b93a7);

// The navy ground with its dot grid (aligned to the screen) over a
// rectangle of g, which sits at screen y oy (0 for the screen itself).
inline void ground(TFT_eSPI& g, int x, int y, int w, int h, int oy) {
  g.fillRect(x, y, w, h, kNavy);
  for (int yy = y + ((8 - (y + oy) % 8) % 8); yy < y + h; yy += 8)
    for (int xx = x + ((8 - x % 8) % 8); xx < x + w; xx += 8) g.drawPixel(xx, yy, kNavyDot);
}

// The game-select carousel's order: the built-in games left of Tetris (where
// it starts), the emulators right of it.
enum class Sys : uint8_t { Koikoi, Bridges, Lights, Gems, Slide, Merge, Link, SameGame, Tetris, Nes, Gb, Snes };
constexpr int kSysCount = 12;

struct Theme {
  const char* name;
  uint16_t accent, card_bg, label;                  // game-select card
  uint16_t screen, header, title, sel_bg, sel_fg;   // ROM list
  uint16_t fg, dim, key_a, key_b;
  uint16_t stripe[4];
  uint8_t nstripe;
};

inline const Theme& theme(Sys s) {
  static const Theme t[kSysCount] = {
    {"KOIKOI", rgb(0xd94f6b), rgb(0x2b141a), rgb(0xffe4ea),
     rgb(0x14240f), rgb(0x22371a), rgb(0xffe4ea), rgb(0xd94f6b), rgb(0x14240f),
     rgb(0xd5e3cc), rgb(0xa9bf9c), rgb(0xd94f6b), rgb(0xd94f6b),
     {rgb(0xd2322d), rgb(0x2f7a3e), rgb(0xf2e6c9), rgb(0x2d5bd0)}, 4},   // koikoi_cards.h's red, pine, face, blue ribbon
    {"BRIDGES", rgb(0x5ec8f0), rgb(0x10232f), rgb(0xe0f5ff),
     rgb(0x0b1620), rgb(0x16303f), rgb(0xe0f5ff), rgb(0x5ec8f0), rgb(0x0b1620),
     rgb(0xc4dce8), rgb(0x86a9bd), rgb(0x5ec8f0), rgb(0x5ec8f0),
     {rgb(0x5ec8f0), rgb(0x6fbf8a), rgb(0xe6d3a8), rgb(0x6fbf8a)}, 4},   // bridges.h's sea, islands, planks
    {"LIGHTS", rgb(0xffc83d), rgb(0x2b230e), rgb(0xfff3d1),
     rgb(0x120f08), rgb(0x2e2612), rgb(0xfff3d1), rgb(0xffc83d), rgb(0x120f08),
     rgb(0xece0bd), rgb(0xa8996f), rgb(0xffc83d), rgb(0xffc83d),
     {rgb(0xffc83d), rgb(0xff9a3d), rgb(0xffc83d), rgb(0xff9a3d)}, 4},   // lights.h's lamps
    {"GEMS", rgb(0x52d68a), rgb(0x12261a), rgb(0xe0ffe9),
     rgb(0x0b140e), rgb(0x173322), rgb(0xe0ffe9), rgb(0x52d68a), rgb(0x0b140e),
     rgb(0xc4e6cf), rgb(0x86ab92), rgb(0x52d68a), rgb(0x52d68a),
     {rgb(0xc9574f), rgb(0xc9a53a), rgb(0x3f9fa8), rgb(0x8a5fc9)}, 4},   // gems.h's regions
    {"15 PUZZLE", rgb(0xf27a6b), rgb(0x2d1716), rgb(0xffe4e0),
     rgb(0x160d0c), rgb(0x341b19), rgb(0xffe4e0), rgb(0xf27a6b), rgb(0x160d0c),
     rgb(0xe6c9c4), rgb(0xb08a84), rgb(0xf27a6b), rgb(0xf27a6b),
     {rgb(0xe0604f), rgb(0xd99a2b), rgb(0x3fa36a), rgb(0x3f7fd0)}, 4},   // slide.h's rows
    {"MERGE", rgb(0x5b8cff), rgb(0x141c33), rgb(0xe2eaff),
     rgb(0x0d1220), rgb(0x1a2440), rgb(0xe2eaff), rgb(0x5b8cff), rgb(0x0d1220),
     rgb(0xc4d0ee), rgb(0x8494bd), rgb(0x5b8cff), rgb(0x5b8cff),
     {rgb(0x3f73c9), rgb(0x1f9a8f), rgb(0x9a7a10), rgb(0xc6302e)}, 4},   // merge.h's tiles
    {"LINK", rgb(0xf5a524), rgb(0x2b2112), rgb(0xfff1d6),
     rgb(0x141009), rgb(0x33281a), rgb(0xfff1d6), rgb(0xf5a524), rgb(0x141009),
     rgb(0xe6d6b8), rgb(0xb09a74), rgb(0xf5a524), rgb(0xf5a524),
     {rgb(0xe5484d), rgb(0x3a7bf0), rgb(0x3fbf6a), rgb(0xf2c21b)}, 4},   // link.h's first lines
    {"SAMEGAME", rgb(0xb48cf0), rgb(0x221a33), rgb(0xf0e6ff),
     rgb(0x14101d), rgb(0x2a2040), rgb(0xf0e6ff), rgb(0xb48cf0), rgb(0x14101d),
     rgb(0xd0c4e6), rgb(0x9a8cb8), rgb(0xb48cf0), rgb(0xb48cf0),
     {rgb(0xf0502a), rgb(0xf2b20a), rgb(0x18c48a), rgb(0x2a9ef0)}, 4},   // samegame.h's blocks
    {"TETRIS", rgb(0x2bd9c5), rgb(0x0f2a2c), rgb(0xd9fffa),
     rgb(0x0c1b1d), rgb(0x123336), rgb(0xd9fffa), rgb(0x2bd9c5), rgb(0x0c1b1d),
     rgb(0x9ad9d1), rgb(0x6fb8b0), rgb(0x2bd9c5), rgb(0x2bd9c5),
     {rgb(0x2bd9c5)}, 1},
    {"NES", rgb(0xe5484d), rgb(0x2b1416), rgb(0xffe1e2),
     rgb(0x161012), rgb(0x3a1c1f), rgb(0xffe1e2), rgb(0xe5484d), rgb(0xffffff),
     rgb(0xd8c4c6), rgb(0x9a8587), rgb(0xe5484d), rgb(0x8e8e93),
     {rgb(0xe5484d), rgb(0x8e8e93)}, 2},
    {"GB", rgb(0x9bbc0f), rgb(0x1b2410), rgb(0xe8f5b8),
     rgb(0x0f170c), rgb(0x306230), rgb(0xe8f5b8), rgb(0x9bbc0f), rgb(0x0f380f),
     rgb(0xb8cf7a), rgb(0x7f9a4a), rgb(0x9bbc0f), rgb(0x8bac0f),
     {rgb(0x9bbc0f), rgb(0x8bac0f), rgb(0x306230), rgb(0x0f380f)}, 4},
    {"SNES", rgb(0xaaaab2), rgb(0x1d1d24), rgb(0xffffff),
     rgb(0x121218), rgb(0x2a2a33), rgb(0xffffff), rgb(0xaaaab2), rgb(0x121218),
     rgb(0xc9c9d1), rgb(0x6f6f7a), rgb(0xdc2828), rgb(0xf0c81e),
     {rgb(0xdc2828), rgb(0xf0c81e), rgb(0x28aa46), rgb(0x325ad2)}, 4},
  };
  return t[(int)s];
}

/* ---- icons ---- */

// Where the icons' animations are at a moment (the design's CSS steps).
struct Anim {
  int fall;     // Tetris: the falling piece's top row, -1..6
  int cart;     // NES: how far the cartridge is in, 0 (out) .. 10 (in)
  bool scan;    // GB: the screen dimmed
  uint8_t dim;  // SNES: bit i set = button i dimmed
  bool bob;     // the selected card's icon up 3px
  int key() const { return (fall + 32) | (cart << 6) | (scan << 11) | (dim << 12) | (bob << 16); }
};

inline Anim anim_at(uint32_t ms) {
  Anim a;
  uint32_t p = ms % 1600;
  a.fall = p < 1200 ? -1 + (int)(p / 150) : 6;   // a row each 150ms, then landed
  // out for 0.6s, in over 0.6s (5 steps), in for 1.2s (the lamp on)
  uint32_t c = ms % 2400;
  a.cart = c < 600 ? 0 : c < 1200 ? (int)((c - 600) / 120 + 1) * 2 : 10;
  a.scan = (ms % 1000) >= 500;
  a.dim = 0;
  for (int i = 0; i < 4; i++)
    if (((ms + 1600 - i * 400) % 1600) >= 800) a.dim |= 1 << i;
  a.bob = (ms % 1200) >= 300 && (ms % 1200) < 900;
  return a;
}

// Draws a system's icon (a 48x48 design grid) at x, y, scaled num/den
// (2/1: 96px). fade < 256 blends it toward bg (a dimmed card).
inline void draw_icon(TFT_eSPI& g, Sys sys, int x, int y, int num, int den, const Anim& a,
                      uint16_t bg, int fade = 256) {
  auto R = [&](int v) { return v * num / den; };
  auto C = [&](uint32_t hex) { uint16_t c = rgb(hex); return fade >= 256 ? c : blend(c, bg, fade); };
  auto rect = [&](int x0, int y0, int w, int h, uint32_t hex) {
    int px = R(x0), py = R(y0);
    int pw = R(x0 + w) - px, ph = R(y0 + h) - py;
    if (pw > 0 && ph > 0) g.fillRect(x + px, y + py, pw, ph, C(hex));
  };
  switch (sys) {
    case Sys::Tetris: {
      // A 9x10 well of 4-unit cells: L, Z, O and J pieces stacked with
      // column 6 left open (no row is complete), a T piece falling onto
      // them a row at a time.
      rect(6, 6, 36, 40, 0x0d1a1f);
      auto cell = [&](int col, int row, uint32_t hex) {
        if (row >= 0) rect(6 + col * 4, 6 + row * 4, 4, 4, hex);
      };
      static const int8_t stack[][2] = {
        {0, 7}, {0, 8}, {0, 9}, {1, 9},   // L
        {1, 8}, {2, 8}, {2, 9}, {3, 9},   // Z
        {4, 8}, {5, 8}, {4, 9}, {5, 9},   // O
        {8, 7}, {8, 8}, {8, 9}, {7, 9},   // J
      };
      static const uint32_t stack_col[4] = {0xf08c28, 0xe5484d, 0xf0c81e, 0x3a7bf0};
      for (int i = 0; i < 16; i++) cell(stack[i][0], stack[i][1], stack_col[i / 4]);
      cell(4, a.fall, 0xb06cf0);                     // the T, point up
      cell(3, a.fall + 1, 0xb06cf0);
      cell(4, a.fall + 1, 0xb06cf0);
      cell(5, a.fall + 1, 0xb06cf0);
      break;
    }
    case Sys::Koikoi: {
      // The cherry's bright (the curtain), from KOIKOI's own card picture
      // (54x80, sampled to the size drawn), lifting a little now and then.
      int up = a.fall >= 2 && a.fall <= 4 ? 2 : 0;
      int cx = 10, cy = 4 - up + 2;
      rect(cx - 1, cy - 1, 29, 42, 0x111111);
      int px = x + R(cx), py = y + R(cy), pw = R(cx + 27) - R(cx), ph = R(cy + 40) - R(cy);
      for (int j = 0; j < ph; j++) {
        const uint16_t* row = ::kCardIcon + (j * 80 / ph) * 54;
        for (int i = 0; i < pw; i++) {
          uint16_t c = row[i * 54 / pw];
          g.drawPixel(px + i, py + j, fade >= 256 ? c : blend(c, bg, fade));
        }
      }
      break;
    }
    case Sys::Bridges: {
      // Four islands on the sea, bridges laid between them one by one.
      rect(1, 1, 46, 46, 0x0a1e2e);
      int laid = a.fall < 1 ? 0 : a.fall < 3 ? 1 : a.fall < 5 ? 2 : 3;
      if (laid >= 1) rect(12, 10, 24, 3, 0xe6d3a8);                                   // top: one
      if (laid >= 2) { rect(32, 12, 3, 24, 0xe6d3a8); rect(37, 12, 3, 24, 0xe6d3a8); } // right: two
      if (laid >= 3) rect(12, 35, 24, 3, 0xe6d3a8);                                   // bottom: one
      static const int8_t kAt[4][2] = {{12, 12}, {36, 12}, {12, 36}, {36, 36}};
      for (auto& p : kAt) {
        g.fillCircle(x + R(p[0]), y + R(p[1]), R(8), C(0x6fbf8a));
        g.fillCircle(x + R(p[0]), y + R(p[1]), max(1, R(7)), C(0x2c4a3a));
      }
      break;
    }
    case Sys::Lights: {
      // A 3x3 board of lamps; the middle one pressed and the cross around
      // it switching, again and again.
      rect(1, 1, 46, 46, 0x0a0805);
      bool on = (a.fall + 1) / 4 % 2 == 0;   // flips about every 0.6s
      static const bool kBase[3][3] = {{true, false, false}, {false, false, true}, {false, true, false}};
      for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
          bool cross = (r == 1) != (c == 1) || (r == 1 && c == 1);
          bool lit = kBase[r][c] != (cross && on);
          rect(4 + c * 14, 4 + r * 14, 12, 12, lit ? 0xffc83d : 0x2a2314);
          if (lit) rect(6 + c * 14, 6 + r * 14, 4, 3, 0xfff3d1);   // its shine
        }
      break;
    }
    case Sys::Gems: {
      // A 4x4 board in four colored regions; its gems show one by one.
      rect(1, 1, 46, 46, 0x060a07);
      static const char kReg[4][5] = {"RRYY", "RTTY", "PTTY", "PPPT"};
      static const int8_t kGem[4][2] = {{1, 0}, {3, 1}, {0, 2}, {2, 3}};   // (col, row)
      auto hex_of = [](char k) -> uint32_t {
        return k == 'R' ? 0xc9574f : k == 'Y' ? 0xc9a53a : k == 'T' ? 0x3f9fa8 : 0x8a5fc9;
      };
      for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) rect(2 + c * 11, 2 + r * 11, 10, 10, hex_of(kReg[r][c]));   // 2..45 in 1..47
      int shown = min(4, max(0, (a.fall + 1) * 4 / 6));   // 0 .. 4, then held
      for (int i = 0; i < shown; i++) {
        int cx = 2 + kGem[i][0] * 11, cy = 2 + kGem[i][1] * 11;
        rect(cx + 4, cy + 2, 2, 6, 0xffffff);   // a small white diamond
        rect(cx + 3, cy + 3, 4, 4, 0xffffff);
        rect(cx + 2, cy + 4, 6, 2, 0xffffff);
      }
      break;
    }
    case Sys::Slide: {
      // A 4x4 sliding puzzle, tiles colored by row; the last one slides
      // down into the gap.
      rect(1, 1, 46, 46, 0x0c0706);
      static const uint32_t kRow[4] = {0xe0604f, 0xd99a2b, 0x3fa36a, 0x3f7fd0};
      for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
          if ((r == 2 || r == 3) && c == 3) continue;   // the moving tile and the gap
          rect(3 + c * 11, 3 + r * 11, 9, 9, kRow[r]);
        }
      int dy = min(11, max(0, (a.fall + 1) * 11 / 4));   // 0 .. 11 units down
      rect(3 + 3 * 11, 3 + 2 * 11 + dy, 9, 9, kRow[3]);
      break;
    }
    case Sys::Merge: {
      // A 4x4 board of tiles; one slides along the top row into its
      // match at the end.
      rect(1, 1, 46, 46, 0x0a0e18);
      static const uint32_t kTile[4][4] = {
        {0, 0, 0, 0x3f73c9},
        {0, 0x4f6a9e, 0, 0x2f86c4},
        {0x1f9a8f, 0x2f86c4, 0x3f73c9, 0x9a7a10},
        {0xc6302e, 0xb8620c, 0x1f9a8f, 0x2f9a4c},
      };
      for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) rect(3 + c * 11, 3 + r * 11, 9, 9, kTile[r][c] ? kTile[r][c] : 0x161d30);
      int col = min(3, max(0, (a.fall + 1) / 2));   // 0..3, then held at the match
      rect(3 + col * 11, 3, 9, 9, 0x3f73c9);
      break;
    }
    case Sys::Link: {
      // A 4x4 board: two pairs' dots, their lines drawn out a cell at a
      // time, then held.
      rect(3, 3, 42, 42, 0x0c0a06);
      static const int8_t red[5][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {3, 1}};
      static const int8_t blue[6][2] = {{0, 1}, {0, 2}, {0, 3}, {1, 3}, {2, 3}, {3, 3}};
      int steps = a.fall + 2;   // 1 .. 8
      auto line = [&](const int8_t (*p)[2], int n, uint32_t hex) {
        for (int i = 0; i < n; i++) {
          if (i > 0 && i < steps) {
            int x0 = min(p[i - 1][0], p[i][0]), y0 = min(p[i - 1][1], p[i][1]);
            int w = abs(p[i][0] - p[i - 1][0]), h = abs(p[i][1] - p[i - 1][1]);
            rect(7 + x0 * 10, 7 + y0 * 10, w * 10 + 4, h * 10 + 4, hex);
          }
        }
        for (int e : {0, n - 1}) {   // the dots
          int cx = R(9 + p[e][0] * 10), cy = R(9 + p[e][1] * 10);   // dots 5..43: centered
          g.fillCircle(x + cx, y + cy, R(4), C(hex));
        }
      };
      line(red, 5, 0xe5484d);
      line(blue, 6, 0x3a7bf0);
      break;
    }
    case Sys::SameGame: {
      // A 5x5 board of blocks, its blue group (four, joined) lighting up
      // as the cursor's choice.
      rect(4, 4, 41, 41, 0x0c0912);   // 1 unit round the blocks (each 7, 8 apart)
      static const char kBoard[5][6] = {"RYGBY", "GRBBR", "YGBRG", "BYGYR", "RRYGB"};
      for (int r = 0; r < 5; r++)
        for (int c = 0; c < 5; c++) {
          char k = kBoard[r][c];
          uint32_t hex = k == 'R' ? 0xf0502a : k == 'Y' ? 0xf2b20a : k == 'G' ? 0x18c48a : 0x2a9ef0;
          bool group = k == 'B' && r <= 2 && c >= 2 && c <= 3;
          if (group && a.scan) hex = 0x9ad6ff;
          rect(5 + c * 8, 5 + r * 8, 7, 7, hex);
        }
      break;
    }
    case Sys::Nes: {
      // A boxy console, a cartridge going into the slot on top: the
      // cartridge first, the body over its lower part.
      rect(13, 22, 22, 2, 0x1b1b1f);                 // the slot
      int cy = 2 + a.cart;
      rect(15, cy, 18, 22, 0x8e8e93);                // the cartridge
      rect(15, cy, 18, 2, 0xa7a7ad);
      rect(18, cy + 4, 12, 9, 0x1b1b1f);
      rect(19, cy + 5, 10, 7, 0xe5484d);             // its label
      rect(18, cy + 15, 12, 1, 0x6b6b70);
      rect(18, cy + 17, 12, 1, 0x6b6b70);
      rect(4, 24, 40, 12, 0xb5b5ba);                 // the body: light top,
      rect(4, 24, 40, 1, 0xd0d0d4);
      rect(4, 36, 40, 8, 0x4a4a52);                  // dark front
      rect(8, 38, 4, 4, 0x1b1b1f);                   // controller ports
      rect(14, 38, 4, 4, 0x1b1b1f);
      rect(37, 39, 3, 2, a.cart == 10 ? 0xe5484d : 0x6b2a2c);   // the lamp, on once it is in
      break;
    }
    case Sys::Gb: {
      rect(10, 2, 28, 44, 0xc9c7bc);
      rect(13, 5, 22, 18, 0x56586b);
      rect(15, 7, 18, 14, a.scan ? 0x7f9431 : 0x9bbc0f);
      rect(18, 12, 4, 4, 0x306230); rect(22, 16, 6, 2, 0x306230);
      rect(15, 30, 6, 2, 0x2b2b33); rect(17, 28, 2, 6, 0x2b2b33);
      rect(27, 30, 3, 3, 0x8b1d4a); rect(31, 28, 3, 3, 0x8b1d4a);
      break;
    }
    case Sys::Snes: {
      g.fillRoundRect(x + R(4), y + R(14), R(44) - R(4), R(34) - R(14), R(8), C(0xb9b9c1));
      rect(9, 22, 9, 3, 0x3b3b44); rect(12, 19, 3, 9, 0x3b3b44);
      static const int8_t b[4][2] = {{35, 20}, {31, 24}, {35, 28}, {31, 16}};
      static const uint32_t col[4] = {0xdc2828, 0xf0c81e, 0x28aa46, 0x325ad2};
      for (int i = 0; i < 4; i++) {
        uint16_t c = rgb(col[i]);
        if (a.dim & (1 << i)) c = blend(c, rgb(0xb9b9c1), 77);   // 30%
        if (fade < 256) c = blend(c, bg, fade);
        int px = R(b[i][0]), py = R(b[i][1]);
        g.fillRect(x + px, y + py, R(b[i][0] + 4) - px, R(b[i][1] + 4) - py, c);
      }
      break;
    }
  }
}

// Text in the built-in 6x8 font, size 1 or 2.
inline void text(TFT_eSPI& g, const char* s, int x, int y, uint16_t fg, uint16_t bg, int size = 1,
                 uint8_t datum = TL_DATUM) {
  g.setTextSize(size);
  g.setTextDatum(datum);
  g.setTextColor(fg, bg);
  g.drawString(s, x, y, 1);
  g.setTextSize(1);
}

// "A PLAY   B BACK" (keys in their colors) centered at y.
inline void key_hints(TFT_eSPI& g, int y, uint16_t fg, uint16_t bg, uint16_t key_a, const char* a_label,
                      uint16_t key_b, const char* b_label) {
  char la[24], lb[24];
  snprintf(la, sizeof(la), " %s", a_label);
  snprintf(lb, sizeof(lb), " %s", b_label);
  int gap = 18;
  int w = g.textWidth("A", 1) + g.textWidth(la, 1) + (b_label ? gap + g.textWidth("B", 1) + g.textWidth(lb, 1) : 0);
  int x = (SCREEN_W - w) / 2;
  g.fillRect(0, y - 6, SCREEN_W, 14, bg);
  text(g, "A", x, y, key_a, bg, 1, ML_DATUM); x += g.textWidth("A", 1);
  text(g, la, x, y, fg, bg, 1, ML_DATUM); x += g.textWidth(la, 1) + gap;
  if (b_label) {
    text(g, "B", x, y, key_b, bg, 1, ML_DATUM); x += g.textWidth("B", 1);
    text(g, lb, x, y, fg, bg, 1, ML_DATUM);
  }
}

// A message on the system's ground (an error), and "B BACK" under it.
inline void message_screen(TFT_eSPI& g, Sys sys, const char* msg, bool back = true) {
  const Theme& t = theme(sys);
  g.fillScreen(t.screen);
  g.setTextDatum(MC_DATUM);
  g.setTextColor(rgb(0xe5484d), t.screen);
  g.drawString(msg, SCREEN_W / 2, SCREEN_H / 2 - 10, 2);
  if (back) {
    int x = (SCREEN_W - g.textWidth("B BACK", 1)) / 2;
    text(g, "B", x, 231, t.key_b, t.screen, 1, ML_DATUM);
    text(g, " BACK", x + g.textWidth("B", 1), 231, t.dim, t.screen, 1, ML_DATUM);
  }
}

// A system's menu header: its icon (animated) and name, a subtitle, the
// battery, over the header color, with the color stripe under it.
class Header {
  public:
    static constexpr int kH = 30;   // and the 2px stripe under it

    ~Header() {
      if (icon_) { icon_->deleteSprite(); delete icon_; }
    }

    void draw(TFT_eSPI& g, Sys sys, const char* subtitle) {
      tft_ = &g;
      sys_ = sys;
      const Theme& t = theme(sys);
      if (!icon_) {
        icon_ = new TFT_eSprite(&g);
        if (!icon_->createSprite(24, 24)) { delete icon_; icon_ = nullptr; }
      }
      g.fillRect(0, 0, SCREEN_W, kH, t.header);
      int sw = SCREEN_W / t.nstripe;
      for (int i = 0; i < t.nstripe; i++)
        g.fillRect(i * sw, kH, i == t.nstripe - 1 ? SCREEN_W - i * sw : sw, 2, t.stripe[i]);
      text(g, t.name, 36, 8, t.title, t.header, 2);
      if (subtitle) text(g, subtitle, 36 + g.textWidth(t.name, 1) * 2 + 8, 14, t.dim, t.header);
      icon_key_ = -1;
      battery_.set_background(t.header);
      battery_.invalidate();
    }

    // The icon's animation and the battery.
    void tick(uint32_t ms, const power::Status& st) {
      if (!tft_) return;
      Anim a = anim_at(ms);
      int key = a.key() & 0xffff;   // no bob here
      if (key != icon_key_ && icon_) {
        icon_key_ = key;
        icon_->fillSprite(theme(sys_).header);
        draw_icon(*icon_, sys_, 0, 0, 1, 2, a, theme(sys_).header);
        icon_->pushSprite(6, 3);
      }
      if (battery_.update(*tft_, st)) battery_.sprite()->pushSprite(SCREEN_W - battery_.width() - 6, 8);
    }

  private:
    TFT_eSPI* tft_{nullptr};
    TFT_eSprite* icon_{nullptr};
    BatteryBadge battery_{BatteryBadge::Layout::Row};
    Sys sys_{Sys::Snes};
    int icon_key_{-1};
};

// The menus' cursor sound (Tetris's, from LittleFS), loaded once into PSRAM
// and kept. While a menu shows, it is the audio source; a game sets its own.
class MenuSound {
  public:
    static MenuSound& get() { static MenuSound s; return s; }

    // Makes it the audio source (loading the sound the first time).
    void attach(audio::Audio& audio) {
      load();
      audio.set_source(&MenuSound::fill_trampoline, this);
    }

    void cursor() { if (pcm_) pos_.store(0); }

  private:
    int16_t* pcm_{nullptr};
    uint32_t len_{0};
    std::atomic<uint32_t> pos_{UINT32_MAX};   // past the end: silent
    bool tried_{false};

    void load() {
      if (tried_) return;
      tried_ = true;
      if (!LittleFS.begin(false)) return;
      File f = LittleFS.open("/tetris/sfx_cursor.raw", "r");
      if (!f) return;
      size_t bytes = f.size();
      pcm_ = (int16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (pcm_) len_ = f.read((uint8_t*)pcm_, bytes) / 2;
      f.close();
    }

    static void fill_trampoline(void* ctx, int16_t* buf, int frames) {
      static_cast<MenuSound*>(ctx)->fill(buf, frames);
    }

    void fill(int16_t* buf, int frames) {
      uint32_t start = pos_.load();
      if (start >= len_) { memset(buf, 0, frames * sizeof(int16_t)); return; }   // silent
      for (int i = 0; i < frames; i++) buf[i] = start + i < len_ ? pcm_[start + i] : 0;
      // on to the next buffer, unless a cursor() restarted it meanwhile
      uint32_t expect = start;
      pos_.compare_exchange_strong(expect, start + frames);
    }
};

// The ROMs in SD's dir (e.g. "/gb"): the names ending in one of exts
// (any case), sorted, at most max of them, stride bytes apart in names.
// saves[i] (if given) says whether <the name without its extension>
// <save_ext> is there too. One pass over the directory through the VFS
// (readdir): SD.openNextFile opened every file, and a save check per ROM
// was an SD lookup each - together ~1.1s for 23 GB ROMs.
inline int scan_roms(const char* dir, std::initializer_list<const char*> exts, char* names, size_t stride, int max,
                     bool* saves = nullptr, const char* save_ext = nullptr) {
  auto ends_with = [](const char* s, const char* ext) {
    size_t n = strlen(s), e = strlen(ext);
    return n > e && strcasecmp(s + n - e, ext) == 0;
  };
  auto base_len = [](const char* s) {
    const char* dot = strrchr(s, '.');
    return dot ? (size_t)(dot - s) : strlen(s);
  };
  char path[64];
  snprintf(path, sizeof(path), "/sd%s", dir);
  DIR* d = opendir(path);
  if (!d) return 0;
  int count = 0;
  std::vector<std::string> save_names;
  while (struct dirent* e = readdir(d)) {
    if (e->d_type == DT_DIR) continue;
    const char* n = e->d_name;
    if (save_ext && ends_with(n, save_ext)) { save_names.emplace_back(n, base_len(n)); continue; }
    if (count >= max) continue;
    for (const char* ext : exts) {
      if (!ends_with(n, ext)) continue;
      char* out = names + count * stride;
      strncpy(out, n, stride - 1);
      out[stride - 1] = '\0';
      count++;
      break;
    }
  }
  closedir(d);
  if (count > 1)
    qsort(names, count, stride, [](const void* a, const void* b) { return strcasecmp((const char*)a, (const char*)b); });
  if (saves) {
    for (int i = 0; i < count; i++) {
      const char* n = names + i * stride;
      size_t bl = base_len(n);
      saves[i] = false;
      for (auto& s : save_names)
        if (s.size() == bl && strncasecmp(s.c_str(), n, bl) == 0) { saves[i] = true; break; }
    }
  }
  return count;
}

// A held button repeating: step() says Press on the press, Repeat every
// kRepeatMs once held for kDelayMs, else None.
class KeyRepeat {
  public:
    enum Step { None, Press, Repeat };
    static constexpr uint32_t kDelayMs = 400, kRepeatMs = 80;

    Step step(bool down, uint32_t now) {
      if (!down) { held_ = false; return None; }
      if (!held_) { held_ = true; next_ = now + kDelayMs; return Press; }
      if ((int32_t)(now - next_) < 0) return None;
      next_ = now + kRepeatMs;
      return Repeat;
    }

  private:
    bool held_{false};
    uint32_t next_{0};
};

// One list cursor move for UP and DOWN held or pressed: a press wraps
// around the ends, a held button stops at them.
inline int list_move(int sel, int count, KeyRepeat& up, KeyRepeat& down, bool up_down, bool down_down) {
  uint32_t now = millis();
  KeyRepeat::Step d = down.step(down_down, now), u = up.step(up_down, now);
  if (d == KeyRepeat::Press) return sel < count - 1 ? sel + 1 : 0;
  if (d == KeyRepeat::Repeat) return sel < count - 1 ? sel + 1 : sel;
  if (u == KeyRepeat::Press) return sel > 0 ? sel - 1 : count - 1;
  if (u == KeyRepeat::Repeat) return sel > 0 ? sel - 1 : sel;
  return sel;
}

/* ---- the ROM list (NES, GB, SNES) ---- */

// A themed list of up to kMaxNames ROM names: a header (the system's icon
// and name, the ROM count, the battery), its color stripe, six rows with
// the selected one highlighted (a cartridge beside it, a long name
// scrolling), a SAVE tag on ROMs with a save, a scrollbar and the keys.
class RomList {
  public:
    static constexpr int kRows = 6;

    // names: count names, stride bytes apart; saves: one flag per name, or null.
    void begin(TFT_eSPI& tft, Sys sys, const char* names, size_t stride, int count, const bool* saves) {
      tft_ = &tft;
      sys_ = sys;
      names_ = names;
      stride_ = stride;
      count_ = count;
      saves_ = saves;
      if (!row_) {
        row_ = new TFT_eSprite(&tft);
        if (!row_->createSprite(kRowW, kRowH)) { delete row_; row_ = nullptr; }
      }
    }

    ~RomList() {
      if (row_) { row_->deleteSprite(); delete row_; }
    }

    uint16_t background() const { return theme(sys_).screen; }

    // The whole screen, sel selected.
    void draw(int sel, const power::Status& st) {
      const Theme& t = theme(sys_);
      TFT_eSPI& g = *tft_;
      sel_ = sel;
      top_ = top_for(sel);
      g.fillScreen(t.screen);
      char n[16];
      snprintf(n, sizeof(n), "%d ROMS", count_);
      header_.draw(g, sys_, n);
      tick(millis(), st);
      for (int k = 0; k < kRows; k++) draw_row(top_ + k);
      draw_scrollbar();
      key_hints(g, 231, t.dim, t.screen, t.key_a, "PLAY", t.key_b, "BACK");
    }

    // Moves the selection, redrawing what changed.
    void select(int sel) {
      if (sel == sel_) return;
      int prev = sel_;
      sel_ = sel;
      sel_at_ = millis();
      int top = top_for(sel);
      if (top != top_) {
        top_ = top;
        for (int k = 0; k < kRows; k++) draw_row(top_ + k);
      } else {
        draw_row(prev);
        draw_row(sel);
      }
      draw_scrollbar();
    }

    // Animations (header icon, a long selected name) and the battery.
    void tick(uint32_t ms, const power::Status& st) {
      header_.tick(ms, st);
      int off = marquee_offset(ms);
      if (off != marquee_drawn_) draw_row(sel_);
    }

  private:
    static constexpr int kListY = 38, kRowPitch = 28, kRowH = 26;
    static constexpr int kRowX = 6, kRowW = SCREEN_W - 18;
    static constexpr int kBarX = SCREEN_W - 7, kBarY = 40, kBarH = kRows * kRowPitch - 2;

    TFT_eSPI* tft_{nullptr};
    TFT_eSprite* row_{nullptr};
    Header header_;
    Sys sys_{Sys::Snes};
    const char* names_{nullptr};
    size_t stride_{0};
    int count_{0};
    const bool* saves_{nullptr};
    int sel_{0}, top_{0};
    uint32_t sel_at_{0};
    int marquee_drawn_{0};

    const char* name(int i) const { return names_ + i * stride_; }

    // As shown: no extension, in capitals (as the design has them).
    void shown_name(int i, char* out, size_t n) const {
      strncpy(out, name(i), n - 1);
      out[n - 1] = '\0';
      char* dot = strrchr(out, '.');
      if (dot && dot != out) *dot = '\0';
      for (char* c = out; *c; c++) *c = (char)toupper((unsigned char)*c);
    }
    // The cursor stays on the third row from the bottom while the list
    // scrolls under it; at either end of the list it moves instead.
    static constexpr int kCursorRow = kRows - 3;
    int top_for(int sel) const {
      int top = sel - kCursorRow;
      int last = count_ > kRows ? count_ - kRows : 0;
      return top < 0 ? 0 : top > last ? last : top;
    }

    // A name with Japanese in it is drawn in PixelMplus (jp_text.h), one
    // without in the menus' face.
    int name_width(const char* shown) const {
      return jp_text::needed(shown) ? jp_text::width(shown) : tft_->textWidth(shown, 1);
    }

    int name_room(int i) const { return kRowW - 24 - (saves_ && saves_[i] ? 40 : 8); }

    // How far a long selected name has scrolled: still for 1s, then 30px/s
    // to its end, still for 1s, and back.
    int marquee_offset(uint32_t ms) const {
      if (sel_ >= count_) return 0;
      char shown[256];
      shown_name(sel_, shown, sizeof(shown));
      int over = name_width(shown) - name_room(sel_);
      if (over <= 0) return 0;
      uint32_t run = (uint32_t)over * 1000 / 30;
      uint32_t cycle = 2 * (1000 + run);
      uint32_t p = (ms - sel_at_) % cycle;
      if (p < 1000) return 0;
      if (p < 1000 + run) return (int)((p - 1000) * 30 / 1000);
      if (p < 2000 + run) return over;
      return over - (int)((p - 2000 - run) * 30 / 1000);
    }

    void draw_row(int i) {
      int k = i - top_;
      if (k < 0 || k >= kRows) return;
      const Theme& t = theme(sys_);
      int y = kListY + k * kRowPitch;
      if (!row_) return;
      TFT_eSprite& r = *row_;
      bool sel = i == sel_;
      uint16_t bg = sel ? t.sel_bg : t.screen;
      r.fillSprite(bg);
      if (i < count_) {
        uint16_t fg = sel ? t.sel_fg : t.fg;
        int off = sel ? marquee_offset(millis()) : 0;
        if (sel) marquee_drawn_ = off;
        char shown[256];
        shown_name(i, shown, sizeof(shown));
        r.setViewport(24, 0, name_room(i), kRowH);
        if (jp_text::needed(shown)) jp_text::draw(r, shown, -off, kRowH / 2 - 6, fg);   // kanji's 12 rows centered
        else text(r, shown, -off, kRowH / 2, fg, bg, 1, ML_DATUM);
        r.resetViewport();
        if (sel) {   // a cartridge beside the selected one
          uint16_t body = blend(t.sel_fg, t.sel_bg, 180);
          r.fillRect(6, 6, 12, 14, body);
          r.fillRect(8, 8, 8, 6, t.key_a == t.sel_bg ? t.sel_fg : t.key_a);
          r.fillRect(8, 16, 8, 2, t.sel_bg);
        }
        if (saves_ && saves_[i]) {
          uint16_t c = sel ? t.sel_fg : t.dim;
          int w = r.textWidth("SAVE", 1) + 6;
          int x = kRowW - w - 6;
          r.drawRect(x, 7, w, 12, c);
          text(r, "SAVE", x + 3, kRowH / 2, c, bg, 1, ML_DATUM);
        }
      }
      r.pushSprite(kRowX, y);
    }

    void draw_scrollbar() {
      const Theme& t = theme(sys_);
      TFT_eSPI& g = *tft_;
      g.fillRect(kBarX, kBarY, 3, kBarH, blend(t.fg, t.screen, 40));
      if (count_ <= kRows) return;
      int h = kBarH * kRows / count_;
      int y = kBarY + (kBarH - h) * sel_ / (count_ - 1);
      g.fillRect(kBarX, y, 3, h, t.sel_bg);
    }
};

}  // namespace ui
}  // namespace yomogame
