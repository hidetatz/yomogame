#pragma once

#include <Arduino.h>
#include <LittleFS.h>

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
#include "tetris/tetris.h"
#include "nes/nes_scene.h"
#include "gb/gb_scene.h"
#include "snes/snes_scene.h"

namespace yomogame {

// The game-select screen: a carousel of the systems (LEFT/RIGHT, or
// UP/DOWN), the selected one's icon animated, A to open it. The cards are
// drawn into a sprite of the band they move in, so a slide repaints only
// that band; idling repaints only the icon.
class SelectScene : public Scene {
  public:
    void enter(Context& ctx) override {
      dirty_ = true;
      prev_ = ctx.buttons.get();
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
        else if (sys == ui::Sys::Nes)    next = new nes::NesScene();
        else if (sys == ui::Sys::Gb)     next = new gb::GbScene();
        else                             next = new snes::SnesScene();
      }
      int to = selected_;
      if (((b.RIGHT && !prev_.RIGHT) || (b.DOWN && !prev_.DOWN)) && selected_ < ui::kSysCount - 1) to++;
      if (((b.LEFT && !prev_.LEFT) || (b.UP && !prev_.UP)) && selected_ > 0) to--;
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
    int selected_{0};
    // The system last opened: a new SelectScene (made on the way back from
    // a system's ROM list) starts on it.
    static inline int last_selected_ = 0;
    bool dirty_{true};
    int anim_key_{-1};

    // The navy ground with its dot grid (aligned to the screen) over a
    // rectangle of g, which sits at screen y oy.
    static void ground(TFT_eSPI& g, int x, int y, int w, int h, int oy) {
      g.fillRect(x, y, w, h, ui::kNavy);
      for (int yy = y + ((8 - (y + oy) % 8) % 8); yy < y + h; yy += 8)
        for (int xx = x + ((8 - x % 8) % 8); xx < x + w; xx += 8) g.drawPixel(xx, yy, ui::kNavyDot);
    }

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

// Logo screen: the yomogi.h mascot image, "YomoGame" below it, and a short
// Game-Boy-style startup chime (converted offline from sound_raw/pikororon.mp3
// to data/boot/pikororon.raw -- 22050Hz mono 16-bit PCM, same format as
// tetris's sound assets). Shown for a fixed 1.5s before the game-select screen.
class BootScene : public Scene {
  public:
    void enter(Context& ctx) override {
      started_ = millis();

      TFT_eSPI& s = ctx.screen;
      s.fillScreen(TFT_BLACK);

      const int logo_x = (SCREEN_W - YOMOGI_240X240_WIDTH) / 2;
      const int logo_y = 70;
      s.setSwapBytes(true);   // matches tetris_rendering.h's use of the same image data
      s.pushImage(logo_x, logo_y, YOMOGI_240X240_WIDTH, YOMOGI_240X240_HEIGHT,
                  yomogi_240x240, YOMOGI_240X240_TRANSPARENT);

      uint16_t light_brown = s.color565(200, 140, 90);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(light_brown, TFT_BLACK);
      s.drawString("YomoGame", SCREEN_W / 2, logo_y + YOMOGI_240X240_HEIGHT + 35, 4);

      play_chime(ctx);
    }

    Scene* tick(Context& ctx) override {
      if (millis() - started_ >= 2000) {
        ctx.audio.set_source(nullptr, nullptr);
#ifdef SNES_AUTOSTART
        return new snes::SnesScene();   // development (env:v2-snes-dev)
#endif
        return new SelectScene();
      }
      return this;
    }

    void exit(Context& ctx) override {
      ctx.audio.set_source(nullptr, nullptr);
      if (chime_) { free(chime_); chime_ = nullptr; }
    }

  private:
    unsigned long started_{0};

    int16_t* chime_{nullptr};
    uint32_t chime_len_{0};      // samples
    volatile uint32_t chime_pos_{0};

    void play_chime(Context& ctx) {
      if (!LittleFS.begin(false)) {
        Serial.println("[boot] LittleFS mount failed");
        return;
      }
      File f = LittleFS.open("/boot/pikororon.raw", "r");
      if (!f) {
        Serial.println("[boot] pikororon.raw not found");
        return;
      }
      size_t bytes = f.size();
      chime_ = (int16_t*)heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (!chime_) { f.close(); return; }
      f.read((uint8_t*)chime_, bytes);
      f.close();
      chime_len_ = bytes / 2;
      chime_pos_ = 0;
      ctx.audio.set_source(&fill_trampoline, this);
    }

    static void fill_trampoline(void* ctx, int16_t* buf, int frames) {
      static_cast<BootScene*>(ctx)->fill(buf, frames);
    }

    // Runs on the core-0 audio task. Plays the chime once, then silence.
    void fill(int16_t* buf, int frames) {
      uint32_t pos = chime_pos_;
      int n = 0;
      if (chime_ && pos < chime_len_) {
        uint32_t avail = chime_len_ - pos;
        n = (uint32_t)frames < avail ? frames : (int)avail;
        memcpy(buf, chime_ + pos, n * sizeof(int16_t));
        chime_pos_ = pos + n;
      }
      for (int i = n; i < frames; i++) buf[i] = 0;
    }
};

class MainLoop {
  public:
    MainLoop(TFT_eSPI& screen, audio::Audio& audio, input::Buttons& buttons) :
      overlay_(audio, 50, 10, 5, 230),
      ctx_{screen, audio, buttons, overlay_, power_} {}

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
        if (!cur->owns_overlay()) overlay_.tick(ctx_.screen, cur->overlay_bg());
        // (re)drawn when a scene starts wanting it (a game after its setup
        // screen, which may have painted over the spot)
        bool want_battery = cur->shell_draws_battery();
        if (want_battery && !shell_battery_) game_battery_.invalidate();
        shell_battery_ = want_battery;
        if (want_battery) draw_game_battery();

        if (millis() - last_poll >= kPowerPollMs) {
          last_poll = millis();
          power_.poll();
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
    BatteryBadge game_battery_{BatteryBadge::Layout::Stacked};
    bool shell_battery_{false};   // drawn for the current scene last tick

    // The games' battery badge, for scenes that draw the panel from this
    // task (Tetris), outside the viewport they may have set.
    void draw_game_battery() {
      TFT_eSPI& s = ctx_.screen;
      int32_t vx = s.getViewportX(), vy = s.getViewportY(), vw = s.getViewportWidth(), vh = s.getViewportHeight();
      bool vd = s.getViewportDatum();
      s.resetViewport();
      push_game_battery(game_battery_, s, power_.status());
      s.setViewport(vx, vy, vw, vh, vd);
    }
    volui::VolumeOverlay overlay_;
    Context ctx_;

    // The battery is nearly flat and USB isn't in: cut it off (ship mode)
    // before the pack's own protection does at 2.5-3.0V. Emulator tasks may
    // still be drawing, so the message is best-effort. Plugging in USB powers
    // the device back up.
    void shutdown_low_battery() {
      Serial.printf("[power] low battery (%dmV), shutting down\n", power_.status().battery_mv);
      TFT_eSPI& s = ctx_.screen;
      s.resetViewport();
      s.fillScreen(TFT_BLACK);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(TFT_RED, TFT_BLACK);
      s.drawString("LOW BATTERY", SCREEN_W / 2, SCREEN_H / 2 - 12, 4);
      s.setTextColor(TFT_WHITE, TFT_BLACK);
      s.drawString("Connect USB to charge", SCREEN_W / 2, SCREEN_H / 2 + 20, 2);
      delay(3000);
      power_.enter_ship_mode();
      // Only reached if ship mode isn't available (V1) or the write failed.
      for (;;) delay(1000);
    }
};

} // namespace yomogame
