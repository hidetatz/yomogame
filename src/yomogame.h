#pragma once

#include <Arduino.h>
#include <LittleFS.h>
#include <SD.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <TFT_eSPI.h>

#include <audio.h>
#include <input.h>
#include <volume_overlay.h>
#include <yomogi.h>

#include "board.h"
#include "battery_badge.h"
#include "menu_ui.h"
#include "power.h"
#include "scene.h"
#include "screen_area.h"
#include "tetris/tetris.h"
#include "samegame/samegame.h"
#include "link/link.h"
#include "merge/merge.h"
#include "slide/slide.h"
#include "gems/gems.h"
#include "lights/lights.h"
#include "bridges/bridges.h"
#include "koikoi/koikoi.h"
#include "nes/nes_scene.h"
#include "gb/gb_scene.h"
#include "snes/snes_scene.h"

namespace yomogame {

// The game-select screen: a carousel of the systems (LEFT/RIGHT, or
// UP/DOWN; held, they go on), the selected one's icon animated, A to open it. The cards are
// drawn into a sprite of the band they move in, so a slide repaints only
// that band; idling repaints only the icon.
class SelectScene : public Scene {
  public:
    void enter(Context& ctx) override {
      dirty_ = true;
      prev_ = ctx.buttons.get();
      // a direction held coming back (from a game's B) doesn't move at once
      key_next_.step(prev_.RIGHT || prev_.DOWN, millis());
      key_prev_.step(prev_.LEFT || prev_.UP, millis());
      selected_ = last_selected_;   // back from a system: on it again
      ui::MenuSound::get().attach(ctx.audio);
      ::Sound::preload();            // Tetris's sound effects, in the background
      band_ = new TFT_eSprite(&ctx.screen);
      if (!band_->createSprite(SCREEN_W, kBandH)) { delete band_; band_ = nullptr; }
      icon_ = new TFT_eSprite(&ctx.screen);
      if (!icon_->createSprite(kIcon, kIcon + kBob)) { delete icon_; icon_ = nullptr; }
      battery_.set_background(ui::kNavy);
    }

    void exit(Context&) override {
      if (band_) { band_->deleteSprite(); delete band_; band_ = nullptr; }
      if (icon_) { icon_->deleteSprite(); delete icon_; icon_ = nullptr; }
    }

    uint16_t overlay_bg() override { return ui::kNavy; }

    Scene* tick(Context& ctx) override {
      TFT_eSPI& s = ctx.screen;
      if (dirty_) { draw(s); dirty_ = false; battery_.invalidate(); }
      if (battery_.update(s, ctx.power.status())) battery_.sprite()->pushSprite(SCREEN_W - battery_.width() - 6, 3);

      input::ButtonState b = ctx.buttons.get();
      Scene* next = this;
      if (b.A && !prev_.A) {
        last_selected_ = selected_;
        ui::Sys sys = (ui::Sys)selected_;
        if      (sys == ui::Sys::Tetris) next = new tetris::TetrisScene();
        else if (sys == ui::Sys::SameGame) next = new samegame::SameGameScene();
        else if (sys == ui::Sys::Link)     next = new link::LinkScene();
        else if (sys == ui::Sys::Merge)    next = new merge::MergeScene();
        else if (sys == ui::Sys::Slide)    next = new slide::SlideScene();
        else if (sys == ui::Sys::Gems)     next = new gems::GemsScene();
        else if (sys == ui::Sys::Lights)   next = new lights::LightsScene();
        else if (sys == ui::Sys::Bridges)  next = new bridges::BridgesScene();
        else if (sys == ui::Sys::Koikoi)   next = new koikoi::KoikoiScene();
        else if (sys == ui::Sys::Nes)    next = new nes::NesScene();
        else if (sys == ui::Sys::Gb)     next = new gb::GbScene();
        else                             next = new snes::SnesScene();
      }
      int to = selected_;
      uint32_t now = millis();
      if (key_next_.step(b.RIGHT || b.DOWN, now) != ui::KeyRepeat::None && selected_ < ui::kSysCount - 1) to++;
      if (key_prev_.step(b.LEFT || b.UP, now) != ui::KeyRepeat::None && selected_ > 0) to--;
      prev_ = b;
      if (to != selected_) { ui::MenuSound::get().cursor(); slide(s, to); }
      else animate(s);
      return next;
    }

  private:
    static constexpr int kTopH = 22;            // "YOMOGAME" and the battery
    static constexpr int kBandY = 22, kBandH = 176;
    static constexpr int kCardW = 150, kCardH = 160, kPitch = 150;
    static constexpr int kIcon = 96, kBob = 3;  // icon size; how far it bobs up
    static constexpr int kSlideSteps = 5;

    BatteryBadge battery_{BatteryBadge::Layout::Row};
    TFT_eSprite* band_{nullptr};
    TFT_eSprite* icon_{nullptr};
    input::ButtonState prev_{};
    ui::KeyRepeat key_next_, key_prev_;   // RIGHT or DOWN, LEFT or UP
    int selected_{0};
    // The system last opened: a new SelectScene (made on the way back from
    // a system's ROM list) starts on it.
    static inline int last_selected_ = (int)ui::Sys::Tetris;
    bool dirty_{true};
    int anim_key_{-1};

    static void ground(TFT_eSPI& g, int x, int y, int w, int h, int oy) { ui::ground(g, x, y, w, h, oy); }

    void draw(TFT_eSPI& s) {
      ground(s, 0, 0, SCREEN_W, SCREEN_H, 0);
      ui::text(s, "YOMOGAME", 6, 7, ui::kNavyText, ui::kNavy);
      draw_band(s, selected_ * 256);
      draw_chrome(s);
      anim_key_ = -1;
      animate(s);
    }

    // The page dots and the key hints, in the selected system's color.
    void draw_chrome(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme((ui::Sys)selected_);
      int x0 = (SCREEN_W - (ui::kSysCount * 6 + (ui::kSysCount - 1) * 6)) / 2;
      for (int i = 0; i < ui::kSysCount; i++)
        s.fillRect(x0 + i * 12, 204, 6, 6, i == selected_ ? t.accent : ui::rgb(0x2a3040));
      // "< > SELECT   A OPEN"
      const char* sel = "< > SELECT";
      int w = s.textWidth(sel, 1) + 18 + s.textWidth("A OPEN", 1);
      int x = (SCREEN_W - w) / 2;
      s.fillRect(0, 225, SCREEN_W, 14, ui::kNavy);
      ui::text(s, sel, x, 231, ui::kNavyText, ui::kNavy, 1, ML_DATUM);
      x += s.textWidth(sel, 1) + 18;
      ui::text(s, "A", x, 231, t.accent, ui::kNavy, 1, ML_DATUM);
      ui::text(s, " OPEN", x + s.textWidth("A", 1), 231, ui::kNavyText, ui::kNavy, 1, ML_DATUM);
    }

    // The cards, the carousel at pos (256 = one system to the right).
    void draw_band(TFT_eSPI& s, int pos) {
      if (!band_) return;
      TFT_eSprite& g = *band_;
      ground(g, 0, 0, SCREEN_W, kBandH, kBandY);
      ui::Anim still = ui::anim_at(0);
      for (int i = 0; i < ui::kSysCount; i++) {
        int d = i * 256 - pos;                      // /256 cards from the center
        int ad = d < 0 ? -d : d;
        if (ad > 2 * 256) continue;
        int near = ad > 256 ? 256 : ad;             // 0 centered .. 256 a card away
        int scale = 256 - near * 72 / 256;          // 1 .. 0.72
        int fade = 256 - near * 154 / 256;          // 1 .. 0.4
        int w = kCardW * scale / 256, h = kCardH * scale / 256;
        int cx = SCREEN_W / 2 + d * kPitch / 256;
        int x = cx - w / 2, y = (kBandH - h) / 2;
        const ui::Theme& t = ui::theme((ui::Sys)i);
        uint16_t bg = ui::blend(t.card_bg, ui::kNavy, fade);
        g.fillRoundRect(x, y, w, h, 8, bg);
        uint16_t edge = ui::blend(t.accent, ui::kNavy, fade);
        g.drawRoundRect(x, y, w, h, 8, edge);
        g.drawRoundRect(x + 1, y + 1, w - 2, h - 2, 7, edge);
        int isz = kIcon * scale / 256;
        int iy = y + (h - (isz + 10 * scale / 256 + 16 * scale / 256)) / 2;
        if (near != 0)   // the centered card's icon is the animated sprite
          ui::draw_icon(g, (ui::Sys)i, cx - isz / 2, iy, isz, 48, still, bg, fade);
        int size = scale > 230 ? 2 : 1;
        ui::text(g, t.name, cx, iy + isz + 10 * scale / 256 + (size == 2 ? 8 : 6),
                 ui::blend(t.label, ui::kNavy, fade), bg, size, MC_DATUM);
      }
      g.pushSprite(0, kBandY);
    }

    // The centered card's icon, when its animation moves on.
    void animate(TFT_eSPI& s) {
      if (!icon_) return;
      ui::Anim a = ui::anim_at(millis());
      if (a.key() == anim_key_) return;
      anim_key_ = a.key();
      const ui::Theme& t = ui::theme((ui::Sys)selected_);
      icon_->fillSprite(t.card_bg);
      ui::draw_icon(*icon_, (ui::Sys)selected_, 0, a.bob ? 0 : kBob, 2, 1, a, t.card_bg);
      int iy = kBandY + (kBandH - kCardH) / 2 + (kCardH - (kIcon + 10 + 16)) / 2;
      icon_->pushSprite(SCREEN_W / 2 - kIcon / 2, iy - kBob);
    }

    // Slides the carousel to system to.
    void slide(TFT_eSPI& s, int to) {
      int from = selected_ * 256, dest = to * 256;
      selected_ = to;
      for (int k = 1; k <= kSlideSteps; k++) draw_band(s, from + (dest - from) * k / kSlideSteps);
      draw_chrome(s);
      anim_key_ = -1;
      animate(s);
    }
};

inline Scene* make_select_scene() { return new SelectScene(); }

// Logo screen: the yomogi.h mascot and YOMOGAME, animated, then the
// game-select screen. (The startup chime, data/boot/pikororon.raw, is no
// longer played: waiting for it made the boot slower.)
class BootScene : public Scene {
  public:
    // ~1.3s (the "Boot screen" design, played at about twice its speed):
    // the screen comes on like a CRT (a line across the middle, then opening
    // up and down to the menus' navy ground), Yomogi (1.5x) bounces up,
    // YOMOGAME drops in a letter at a time and a shine runs over it, and the
    // four systems' colors draw out under it. Drawn a step at a time from
    // tick(). No chime: it held the screen up ~0.9s longer.
    void enter(Context& ctx) override {
      started_ = millis();
      TFT_eSPI& s = ctx.screen;
      s.fillScreen(TFT_BLACK);
      cat_ = new TFT_eSprite(&s);
      if (!cat_->createSprite(kCatW, kCatSpan)) { delete cat_; cat_ = nullptr; }
      word_ = new TFT_eSprite(&s);
      if (!word_->createSprite(SCREEN_W, kWordH)) { delete word_; word_ = nullptr; }
    }

    uint16_t overlay_bg() override { return ui::kNavy; }

    Scene* tick(Context& ctx) override {
      uint32_t t = millis() - started_;
      animate(ctx.screen, t);
      if (t >= kDoneMs) {
#ifdef SNES_AUTOSTART
        return new snes::SnesScene();   // development (env:v2-snes-dev)
#endif
#ifdef GB_AUTOSTART
        return new gb::GbScene();       // development (env:v2-gb-link-dev with GB_ROM set)
#endif
        return new SelectScene();
      }
      return this;
    }

    void exit(Context&) override {
      if (cat_) { cat_->deleteSprite(); delete cat_; cat_ = nullptr; }
      if (word_) { word_->deleteSprite(); delete word_; word_ = nullptr; }
    }

  private:
    static constexpr uint32_t kDoneMs = 1300;   // all drawn by ~1.0s, then held a moment
    static constexpr int kMidY = SCREEN_H / 2;
    // Yomogi at 1.5x; its sprite spans the bounce (24px below its place, 6 above)
    static constexpr int kCatW = YOMOGI_240X240_WIDTH * 3 / 2, kCatH = YOMOGI_240X240_HEIGHT * 3 / 2;
    static constexpr int kCatX = (SCREEN_W - kCatW) / 2, kCatY = 52, kCatTop = kCatY - 6, kCatSpan = kCatH + 30;
    // YOMOGAME: the 6x8 font at 4x (24x32), 2px apart
    static constexpr int kWordY = 134, kWordH = 40, kLetterW = 24, kLetterGap = 2;
    static constexpr int kWordW = 8 * kLetterW + 7 * kLetterGap, kWordX = (SCREEN_W - kWordW) / 2;
    static constexpr int kBarY = 186, kBarW = 40, kBarH = 4, kBarGap = 6;

    TFT_eSprite* cat_{nullptr};
    TFT_eSprite* word_{nullptr};
    int line_drawn_{0}, open_drawn_{0}, cat_drawn_{-100}, word_key_{-1}, bars_drawn_[ui::kSysCount]{};

    void animate(TFT_eSPI& s, uint32_t t) {
      // 1. a white line across the middle (0-80ms), then the ground opening
      //    out from it up and down (80-180ms)
      if (t < 80) {
        int w = SCREEN_W * (int)t / 80;
        if (w > line_drawn_) { s.fillRect((SCREEN_W - w) / 2, kMidY - 1, w, 2, TFT_WHITE); line_drawn_ = w; }
        return;
      }
      int open = t >= 180 ? kMidY : kMidY * (int)(t - 80) / 100;
      if (open > open_drawn_) {
        int from = open_drawn_ == 0 ? 0 : open_drawn_;
        if (open_drawn_ == 0) ui::ground(s, 0, kMidY - 1, SCREEN_W, 2, 0);   // over the line
        ui::ground(s, 0, kMidY - open, SCREEN_W, open - from, 0);
        ui::ground(s, 0, kMidY + from, SCREEN_W, open - from, 0);
        open_drawn_ = open;
      }
      if (t < 180) return;

      // 2. Yomogi: comes in 24px low (200ms), up to 6px high (300ms), settles (360ms)
      if (t >= 200 && cat_) {
        int dy = t < 300 ? 24 - 30 * (int)(t - 200) / 100 : t < 360 ? -6 + 6 * (int)(t - 300) / 60 : 0;
        dy = dy / 3 * 3;   // in steps, like the design
        if (dy != cat_drawn_) { draw_cat(dy); cat_drawn_ = dy; }
      }

      // 3. YOMOGAME, a letter each 40ms from 360ms, and a shine over it at 680-840ms
      if (t >= 360 && word_) {
        int key = 0;
        int st[8];
        for (int i = 0; i < 8; i++) {
          int lt = (int)t - 360 - i * 40;
          st[i] = lt < 0 ? 0 : lt < 25 ? 1 : lt < 120 ? 2 : 3;   // hidden, up and white, white, settled
          key = key * 4 + st[i];
        }
        int shine = -1;   // the letter under the shine
        if (t >= 680 && t < 840) shine = (int)(t - 680) * 9 / 160;
        key = key * 16 + (shine + 1);
        if (key != word_key_) { draw_word(s, st, shine); word_key_ = key; }
      }

      // 4. the systems' colors, 30ms apart from 800ms, each over 100ms
      if (t >= 800) {
        int x0 = (SCREEN_W - (ui::kSysCount * kBarW + (ui::kSysCount - 1) * kBarGap)) / 2;
        for (int i = 0; i < ui::kSysCount; i++) {
          int lt = (int)t - 800 - i * 30;
          int w = lt <= 0 ? 0 : lt >= 100 ? kBarW : kBarW * lt / 100;
          w = w / 8 * 8;
          if (w > bars_drawn_[i]) {
            s.fillRect(x0 + i * (kBarW + kBarGap), kBarY, w, kBarH, ui::theme((ui::Sys)i).accent);
            bars_drawn_[i] = w;
          }
        }
      }
    }

    // Yomogi at 1.5x (each pixel the nearest of the image's), dy from its
    // place, over the ground.
    void draw_cat(int dy) {
      ui::ground(*cat_, 0, 0, kCatW, kCatSpan, kCatTop);
      int oy = kCatY + dy - kCatTop;
      for (int y = 0; y < kCatH; y++)
        for (int x = 0; x < kCatW; x++) {
          uint16_t c = yomogi_240x240[(y * 2 / 3) * YOMOGI_240X240_WIDTH + x * 2 / 3];
          if (c != YOMOGI_240X240_TRANSPARENT) cat_->drawPixel(x, oy + y, c);
        }
      cat_->pushSprite(kCatX, kCatTop);
    }

    // The word band: each letter in its state, the shine's letter white.
    void draw_word(TFT_eSPI& s, const int* st, int shine) {
      TFT_eSprite& g = *word_;
      ui::ground(g, 0, 0, SCREEN_W, kWordH, kWordY);
      static const char kWord[] = "YOMOGAME";
      g.setTextSize(4);
      g.setTextDatum(TL_DATUM);
      for (int i = 0; i < 8; i++) {
        if (st[i] == 0) continue;
        char ch[2] = {kWord[i], 0};
        int x = kWordX + i * (kLetterW + kLetterGap), y = st[i] == 1 ? 0 : 4;
        bool white = st[i] < 3 || i == shine;
        g.setTextColor(ui::rgb(0x2a3040));
        g.drawString(ch, x + 2, y + 2, 1);   // shadow
        g.setTextColor(white ? TFT_WHITE : ui::rgb(0xe6e9f0));
        g.drawString(ch, x, y, 1);
      }
      g.setTextSize(1);
      g.pushSprite(0, kWordY);
    }

  private:
    unsigned long started_{0};
};

class MainLoop {
  public:
    MainLoop(TFT_eSPI& screen, audio::Audio& audio, input::Buttons& buttons) :
      overlay_(audio, 50, 10, 5, 230),
      game_overlay_(audio, kGameVolumeW, kGameVolumeH, kGameVolumeX, kGameVolumeY),
      ctx_{screen, audio, buttons, overlay_, game_overlay_, power_} {}

    void run() {
      power_.begin();
      power_.poll();
      ctx_.audio.begin(); // I2S bring-up on core 0
      while (!ctx_.audio.initialized()) delay(5);

      Scene* cur = new BootScene();
      cur->enter(ctx_);

      TickType_t last = xTaskGetTickCount();
      unsigned long last_poll = millis();
      for (;;) {
        Scene* next = cur->tick(ctx_);
        bool shell_overlay = !cur->owns_overlay();
        if (shell_overlay && !shell_overlay_) overlay_.sync();   // a scene's own bar was showing changes
        shell_overlay_ = shell_overlay;
        if (shell_overlay) overlay_.tick(ctx_.screen, cur->overlay_bg());
        // (re)drawn when a scene starts wanting it (a game after its setup
        // screen, which may have painted over the spot)
        bool want_battery = cur->shell_draws_battery();
        if (want_battery && !shell_battery_) game_battery_.invalidate();
        shell_battery_ = want_battery;
        if (want_battery) {
          game_battery_.set_background(cur->overlay_bg());   // the scene's ground around it
          draw_game_battery();
        }

        if (millis() - last_poll >= kPowerPollMs) {
          last_poll = millis();
          power_.poll();
#ifdef BATTERY_LOG
          battery_log(nullptr);
#endif
          if (power_.low_battery_shutdown_due()) shutdown_low_battery();
        }

        if (next != cur) {
          cur->exit(ctx_);
          delete cur;
          ctx_.screen.fillScreen(TFT_BLACK);
          game_battery_.invalidate();
          cur = next;
          cur->enter(ctx_);
        }

        vTaskDelayUntil(&last, pdMS_TO_TICKS(16));
        vTaskDelay(1);
      }
    }

  private:
    static constexpr unsigned long kPowerPollMs = 3000;

    power::Power power_;
    BatteryBadge game_battery_{BatteryBadge::Layout::Column};
    bool shell_battery_{false};   // drawn for the current scene last tick

    // The games' battery badge, for scenes that draw the panel from this
    // task (Tetris), outside the viewport they may have set.
    void draw_game_battery() {
      TFT_eSPI& s = ctx_.screen;
      int32_t vx = s.getViewportX(), vy = s.getViewportY(), vw = s.getViewportWidth(), vh = s.getViewportHeight();
      bool vd = s.getViewportDatum();
      screen_area::use(s);
      push_game_battery(game_battery_, s, power_.status());
      s.setViewport(vx, vy, vw, vh, vd);
    }
    volui::VolumeOverlay overlay_;
    volui::VolumeOverlay game_overlay_;
    bool shell_overlay_{true};   // last tick, the shell's overlay was the one drawn
    Context ctx_;

#ifdef BATTERY_LOG
    // Battery measurement (env:v2-batlog): every 10s, a line to SD
    // /batlog.csv (once a scene has mounted the card) and to Serial:
    //   ms,battery_mv,sys_mv,charge_ma,chrg_stat,usb,percent
    // Each boot starts with a "# boot" line; note (if any) goes in as is.
    unsigned long batlog_last_{0};
    bool batlog_booted_{false};
    void battery_log(const char* note) {
      if (!note && batlog_last_ && millis() - batlog_last_ < 10000) return;
      power::Status st = power_.status();
      if (!st.valid) return;
      char line[96];
      if (note) snprintf(line, sizeof(line), "%s\n", note);
      else snprintf(line, sizeof(line), "%lu,%d,%d,%d,%d,%d,%d\n", millis(), st.battery_mv, st.sys_mv, st.charge_ma,
                    st.chrg_stat, st.usb_power, st.percent);
      Serial.printf("[batlog] %s", line);
      if (!note) batlog_last_ = millis();
      if (SD.cardType() == CARD_NONE) return;   // not mounted yet
      File f = SD.open("/batlog.csv", FILE_APPEND);
      if (!f) return;
      if (!batlog_booted_) {
        batlog_booted_ = true;
        f.printf("# boot reset_reason=%d\n", (int)esp_reset_reason());
      }
      f.print(line);
      Serial.printf("[batlog] /batlog.csv: %u bytes\n", (unsigned)f.size());
      f.close();   // on SD now: the battery may run out any time
    }
#endif

    // The battery is nearly flat and USB isn't in: cut it off (ship mode)
    // before the pack's own protection does at 2.5-3.0V. Ship mode is armed
    // first, with the charger's own delay, so the cut-off happens even if
    // this chip browns out or resets while showing the message. Emulator
    // tasks may still be drawing, so the message is best-effort. Plugging in
    // USB powers the device back up.
    void shutdown_low_battery() {
      Serial.printf("[power] low battery (%dmV), shutting down\n", power_.status().battery_mv);
      power_.enter_ship_mode(true);
#ifdef BATTERY_LOG
      battery_log("# low battery shutdown");
#endif
      TFT_eSPI& s = ctx_.screen;
      screen_area::use(s);
      s.fillScreen(TFT_BLACK);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(TFT_RED, TFT_BLACK);
      s.drawString("LOW BATTERY", SCREEN_W / 2, SCREEN_H / 2 - 12, 4);
      s.setTextColor(TFT_WHITE, TFT_BLACK);
      s.drawString("Connect USB to charge", SCREEN_W / 2, SCREEN_H / 2 + 20, 2);
      delay(3000);
      power_.enter_ship_mode();   // now, rather than in 10-15s
      // Only reached if the ship-mode write failed.
      for (;;) delay(1000);
    }
};

} // namespace yomogame
