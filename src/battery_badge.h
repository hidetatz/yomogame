#pragma once

#include <Arduino.h>
#include <TFT_eSPI.h>

#include "board.h"
#include "power.h"

namespace yomogame {

// The battery level as the game-select screen shows it: a battery outline
// filled by the level (green, red at 20% or less, yellow while charging) and
// the percentage. Drawn into its own sprite, redrawn only when the reading
// changes. Two layouts: the menu's (icon left of the text) and the games'
// (icon above the text, to fit the 32px beside a 256-wide picture).
//
// Only memory is touched while drawing, so a task that drives the panel
// another way (the SNES scene, over spi_master) can draw it too and send
// pixels() itself: they are big-endian RGB565, as the panel takes them.
class BatteryBadge {
  public:
    enum class Layout { Row, Stacked };

    explicit BatteryBadge(Layout layout) : layout_(layout) {}

    int width() const { return layout_ == Layout::Row ? 56 : 32; }
    int height() const { return layout_ == Layout::Row ? 14 : 22; }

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

      const int body_w = 20, body_h = 10;
      const bool row = layout_ == Layout::Row;
      // the icon (20x10 and a 2px terminal) at the left, or centered on top
      const int body_x = row ? 0 : (width() - (body_w + 2)) / 2;
      const int body_y = row ? (height() - body_h) / 2 : 0;
      s.drawRect(body_x, body_y, body_w, body_h, TFT_WHITE);
      s.fillRect(body_x + body_w, body_y + 3, 2, body_h - 6, TFT_WHITE);   // terminal nub

      int fill_w = (body_w - 4) * pct / 100;
      uint16_t fill_color = charging ? TFT_YELLOW : pct <= 20 ? TFT_RED : TFT_GREEN;
      if (fill_w > 0) s.fillRect(body_x + 2, body_y + 2, fill_w, body_h - 4, fill_color);

      char buf[6];
      snprintf(buf, sizeof(buf), "%d%%", pct);
      s.setTextColor(charging ? TFT_YELLOW : TFT_WHITE, bg_);
      if (row) {
        s.setTextDatum(ML_DATUM);
        s.drawString(buf, body_x + body_w + 6, height() / 2, 1);
      } else {
        s.setTextDatum(TC_DATUM);
        s.drawString(buf, width() / 2, body_h + 4, 1);
      }
    }
};

// Where the games show it: the top of the 32px right of a 256-wide picture
// (SNES, NES), which the GB and Tetris (240 wide) leave free too. V1's
// panel has no room beside the pictures: none there.
static constexpr bool kGameBattery = SCREEN_W >= 320;
static constexpr int kGameBatteryX = SCREEN_W - 32, kGameBatteryY = 4;

// For scenes drawing through TFT_eSPI: redraw the games' badge if needed.
inline void push_game_battery(BatteryBadge& badge, TFT_eSPI& tft, const power::Status& st, bool force = false) {
  if (!kGameBattery) return;
  if (badge.update(tft, st, force)) badge.sprite()->pushSprite(kGameBatteryX, kGameBatteryY);
}

}  // namespace yomogame
