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
#include "power.h"
#include "scene.h"
#include "tetris/tetris.h"
#include "nes/nes_scene.h"
#include "gb/gb_scene.h"
#include "snes/snes_scene.h"

namespace yomogame {

// Battery percentage readout shown in the corner of the game-select screen.
// Redraws into its own sprite so the periodic refresh doesn't flicker the
// rest of the menu. The value comes from Context::power, which the shell
// polls; this only redraws when it changes (or the menu just redrew).
class BatteryIndicator {
  public:
    void tick(TFT_eSPI& s, const power::Status& st, bool force = false) {
      if (!st.valid) return;
      bool changed = st.percent != last_pct_ || st.charging != last_charging_;
      if (!changed && !force && sprite_) return;
      last_pct_ = st.percent;
      last_charging_ = st.charging;

      if (!sprite_) {
        sprite_ = new TFT_eSprite(&s);
        sprite_->createSprite(kWidth, kHeight);
      }
      draw(st.percent, st.charging);
      sprite_->pushSprite(kX, kY);
    }

  private:
    static constexpr int kWidth = 56, kHeight = 14;
    static constexpr int kX = SCREEN_W - kWidth - 4, kY = 4; // top-right corner

    TFT_eSprite* sprite_{nullptr};
    int last_pct_{-1};
    bool last_charging_{false};

    void draw(int pct, bool charging) {
      sprite_->fillSprite(TFT_BLACK);

      const int body_w = 20, body_h = 10, body_x = 0, body_y = (kHeight - body_h) / 2;
      sprite_->drawRect(body_x, body_y, body_w, body_h, TFT_WHITE);
      sprite_->fillRect(body_x + body_w, body_y + 3, 2, body_h - 6, TFT_WHITE); // terminal nub

      int fill_w = (body_w - 4) * pct / 100;
      uint16_t fill_color = charging ? TFT_YELLOW : pct <= 20 ? TFT_RED : TFT_GREEN;
      if (fill_w > 0) sprite_->fillRect(body_x + 2, body_y + 2, fill_w, body_h - 4, fill_color);

      char buf[6];
      snprintf(buf, sizeof(buf), "%d%%", pct);
      sprite_->setTextDatum(ML_DATUM);
      sprite_->setTextColor(charging ? TFT_YELLOW : TFT_WHITE, TFT_BLACK);
      sprite_->drawString(buf, body_x + body_w + 6, kHeight / 2, 1);
    }
};

class SelectScene : public Scene {
  public:
    void enter(Context& ctx) override {
      dirty_ = true;
      prev_ = ctx.buttons.get();
    }

    Scene* tick(Context& ctx) override {
      bool just_redrew = dirty_;
      if (dirty_) { draw(ctx); dirty_ = false; }
      battery_.tick(ctx.screen, ctx.power.status(), just_redrew);

      int prev_selected = selected_;

      input::ButtonState b = ctx.buttons.get();
      Scene* next = this;
      if (b.A && !prev_.A) {
        if      (selected_ == 0) next = new tetris::TetrisScene();
        else if (selected_ == 1) next = new nes::NesScene();
        else if (selected_ == 2) next = new gb::GbScene();
        else                     next = new snes::SnesScene();
      }
      if (b.DOWN && !prev_.DOWN && selected_ < kCount - 1) selected_++;
      if (b.UP   && !prev_.UP   && selected_ > 0)          selected_--;
      // Repaint only the two items that changed: a full redraw starts with
      // fillScreen, which shows as a black flash on every cursor move.
      if (selected_ != prev_selected) {
        draw_item(ctx.screen, prev_selected);
        draw_item(ctx.screen, selected_);
      }
      prev_ = b;
      return next;
    }

  private:
    BatteryIndicator battery_;
    static constexpr int kCount = 4;
    static constexpr const char* kNames[kCount] = {"TETRIS", "NES", "GB", "SNES"};

    input::ButtonState prev_{};
    int selected_{0};
    bool dirty_{true};

    // No TFT_eSPI built-in brown is light enough for text on black, so
    // these are hand-picked rather than named constants.
    static uint16_t light_brown(TFT_eSPI& s) { return s.color565(200, 140, 90); }
    static uint16_t dark_brown(TFT_eSPI& s)  { return s.color565(90, 50, 20); }

    void draw(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      s.fillScreen(TFT_BLACK);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(light_brown(s), TFT_BLACK);
      s.drawString("SELECT GAME", SCREEN_W / 2, 30, 2);

      for (int i = 0; i < kCount; i++) draw_item(s, i);

      s.setTextDatum(MC_DATUM);
      s.setTextColor(light_brown(s), TFT_BLACK);
      s.drawString("UP/DOWN + A", SCREEN_W / 2, 226, 1);   // clear of the last item (ends at 208)
    }

    void draw_item(TFT_eSPI& s, int i) {
      const int w = 150, h = 32, x = (SCREEN_W - w) / 2;
      int y = 56 + i * 40;
      bool sel = i == selected_;
      uint16_t bg = sel ? dark_brown(s) : TFT_BLACK;
      s.drawRect(x, y, w, h, TFT_WHITE);
      s.fillRect(x + 1, y + 1, w - 2, h - 2, bg);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(TFT_WHITE, bg);
      s.drawString(kNames[i], SCREEN_W / 2, y + h / 2, 2);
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
        if (!cur->owns_overlay()) overlay_.tick(ctx_.screen, TFT_BLACK);

        if (millis() - last_poll >= kPowerPollMs) {
          last_poll = millis();
          power_.poll();
          if (power_.low_battery_shutdown_due()) shutdown_low_battery();
        }

        if (next != cur) {
          cur->exit(ctx_);
          delete cur;
          ctx_.screen.fillScreen(TFT_BLACK);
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
