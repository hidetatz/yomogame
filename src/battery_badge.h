#pragma once

#include <Arduino.h>
#include <TFT_eSPI.h>

#include "board.h"
#include "power.h"

namespace yomogame {

// The battery level: a battery outline filled by the level (green, yellow
// at 50% or less, red at 10% or less; green while charging).
// The game-select screen shows the percentage next to it. Drawn into its own sprite, redrawn only when the reading
// changes. Two layouts: the menu's (icon left of the text) and the games'
// (an upright icon alone, with a lightning bolt while charging, to fit the
// 13px right of a 256-wide picture).
//
// Only memory is touched while drawing, so a task that drives the panel
// another way (the SNES scene, over spi_master) can draw it too and send
// pixels() itself: they are big-endian RGB565, as the panel takes them.
class BatteryBadge {
  public:
    enum class Layout { Row, Column };

    explicit BatteryBadge(Layout layout) : layout_(layout) {}

    int width() const { return layout_ == Layout::Row ? 56 : 9; }
    int height() const { return layout_ == Layout::Row ? 14 : 20; }

    // Redraws the sprite if the reading changed (or with force); true if it
    // did. Nothing before the first valid reading.
    bool update(TFT_eSPI& tft, const power::Status& st, bool force = false) {
      if (!st.valid) return false;
      bool changed = st.percent != last_pct_ || st.charging != last_charging_;
      if (!changed && !force && sprite_) return false;
      if (!sprite_) {
        sprite_ = new TFT_eSprite(&tft);
        if (!sprite_->createSprite(width(), height())) {
          delete sprite_;
          sprite_ = nullptr;
          return false;
        }
      }
      last_pct_ = st.percent;
      last_charging_ = st.charging;
      draw(st.percent, st.charging);
      return true;
    }

    // The next update draws even if the reading is the same (after the
    // panel was cleared).
    void invalidate() { last_pct_ = -1; }

    // The color around it (black unless set): match what it is drawn on.
    void set_background(uint16_t bg) {
      if (bg != bg_) { bg_ = bg; invalidate(); }
    }

    TFT_eSprite* sprite() { return sprite_; }
    const uint16_t* pixels() { return sprite_ ? (const uint16_t*)sprite_->getPointer() : nullptr; }

  private:
    Layout layout_;
    TFT_eSprite* sprite_{nullptr};
    int last_pct_{-1};
    bool last_charging_{false};
    uint16_t bg_{TFT_BLACK};

    void draw(int pct, bool charging) {
      TFT_eSprite& s = *sprite_;
      s.fillSprite(bg_);
      uint16_t fill_color = charging || pct > 50 ? TFT_GREEN : pct > 10 ? TFT_YELLOW : TFT_RED;
      if (layout_ == Layout::Column) {
        // upright: a 3x2 terminal, a 9x18 body filled from the bottom
        // (inside: 5x14, 1px in from the outline)
        s.fillRect(3, 0, 3, 2, TFT_WHITE);
        s.drawRect(0, 2, 9, 18, TFT_WHITE);
        int fill_h = (14 * pct + 50) / 100;
        if (pct > 0 && fill_h == 0) fill_h = 1;
        if (fill_h > 0) s.fillRect(2, 4 + 14 - fill_h, 5, fill_h, fill_color);
        if (charging) {
          // a lightning bolt over it: black on the fill, white above it
          static const char* kBolt[9] = {"...##", "..##.", ".##..", "##...", "#####",
                                         "...##", "..##.", ".##..", "##..."};
          for (int y = 0; y < 9; y++)
            for (int x = 0; x < 5; x++)
              if (kBolt[y][x] == '#') {
                int py = 6 + y;
                s.drawPixel(2 + x, py, py >= 4 + 14 - fill_h ? TFT_BLACK : TFT_WHITE);
              }
        }
        return;
      }

      const int body_w = 20, body_h = 10;
      // the icon (20x10 and a 2px terminal) at the left
      const int body_x = 0;
      const int body_y = (height() - body_h) / 2;
      s.drawRect(body_x, body_y, body_w, body_h, TFT_WHITE);
      s.fillRect(body_x + body_w, body_y + 3, 2, body_h - 6, TFT_WHITE);   // terminal nub

      int fill_w = (body_w - 4) * pct / 100;
      if (fill_w > 0) s.fillRect(body_x + 2, body_y + 2, fill_w, body_h - 4, fill_color);

      char buf[6];
      snprintf(buf, sizeof(buf), "%d%%", pct);
      s.setTextColor(charging ? TFT_YELLOW : TFT_WHITE, bg_);
      s.setTextDatum(ML_DATUM);
      s.drawString(buf, body_x + body_w + 6, height() / 2, 1);
    }
};

// Where the games show it: at the top of the 13px right of a 256-wide
// picture (SNES, NES), 2px from it; the GB and Tetris (240 wide) leave it
// free too.
static constexpr int kGameBatteryX = SCREEN_W - 11, kGameBatteryY = 4;
// The games' volume bar: upright, in the same column, under the battery
// (and GB's LINK mark, y 32-63).
static constexpr int kGameVolumeX = kGameBatteryX, kGameVolumeY = 70, kGameVolumeW = 9, kGameVolumeH = 160;

// For scenes drawing through TFT_eSPI: redraw the games' badge if needed.
inline void push_game_battery(BatteryBadge& badge, TFT_eSPI& tft, const power::Status& st, bool force = false) {
  if (badge.update(tft, st, force)) badge.sprite()->pushSprite(kGameBatteryX, kGameBatteryY);
}

}  // namespace yomogame
