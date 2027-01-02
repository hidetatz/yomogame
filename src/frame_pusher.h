#pragma once

#include <Arduino.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include <TFT_eSPI.h>
#include <volume_overlay.h>

#include "battery_badge.h"
#include "power.h"
#include "board.h"

namespace yomogame {

// Double-buffered frame handoff for the emulators. The emulator task renders
// into back() (src_w x src_h) then calls present(); a dedicated core-0 task
// does the blocking panel push (optionally nearest-neighbour upscaling to
// dst_w x dst_h) plus the volume overlay, so the emulator never stalls on the
// display. Frames are dropped if the push can't keep up. With a power::Power,
// the battery badge is kept up to date beside the picture (battery_badge.h).
//
// Buffers hold big-endian RGB565 (pushed with setSwapBytes(false)).
class FramePusher {
  public:
    // Call once, on the task that will call present(). The whole panel is
    // cleared here so any border stays black.
    bool begin(TFT_eSPI& screen, volui::VolumeOverlay* overlay,
               int src_w, int src_h, int dst_w, int dst_h, int dst_x, int dst_y,
               power::Power* power = nullptr) {
      screen_ = &screen;
      overlay_ = overlay;
      power_ = power;
      sw_ = src_w; sh_ = src_h;
      dw_ = dst_w; dh_ = dst_h; x_ = dst_x; y_ = dst_y;
      scale_ = (sw_ != dw_) || (sh_ != dh_);

      size_t bytes = (size_t)sw_ * sh_ * sizeof(uint16_t);
      buf_[0] = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      buf_[1] = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!buf_[0] || !buf_[1]) return false;

      if (scale_) {
        if (dw_ > (int)(sizeof(xmap_) / sizeof(xmap_[0]))) return false;
        for (int ox = 0; ox < dw_; ox++) xmap_[ox] = (int16_t)(ox * sw_ / dw_);
      }

      sem_ = xSemaphoreCreateBinary();
      screen.fillScreen(TFT_BLACK);
      xTaskCreatePinnedToCore(trampoline, "fpush", 4096, this, 2, &task_, 0);
      return true;
    }

    // Optional: a small "LINK" mark under the battery badge, from fn's
    // answer each frame: 0 none, 1 searching (grey), 2 connected (green).
    void set_link_mark(uint8_t (*fn)()) { link_fn_ = fn; }

    // Waits until the display task has finished the last push: then the
    // calling task may draw on the panel itself (an in-game menu), as long
    // as it calls present() only once it is done.
    void wait_idle() { while (busy_) vTaskDelay(1); }

    // The buffer to render the next frame into (src_w x src_h).
    uint16_t* back() { return buf_[emu_idx_]; }

    // Hand the just-rendered back buffer to the display task and flip. Drops the
    // frame if the previous push is still running.
    void present() {
      if (!buf_[0] || busy_) return;
      disp_idx_ = emu_idx_;
      emu_idx_ ^= 1;
      busy_ = true;
      xSemaphoreGive(sem_);
    }

  private:
    static constexpr int kMaxDstW = 320;
    volatile int16_t stat_[2]{0, 0};
    volatile bool stat_new_{false};
    volatile uint32_t shown_n_{0};
    uint32_t emu_n_{0}, shown_last_{0}, fps_t_{0};

    TFT_eSPI* screen_{nullptr};
    volui::VolumeOverlay* overlay_{nullptr};
    power::Power* power_{nullptr};
    BatteryBadge battery_{BatteryBadge::Layout::Column};
    uint16_t* buf_[2]{nullptr, nullptr};
    int sw_{0}, sh_{0}, dw_{0}, dh_{0}, x_{0}, y_{0};
    bool scale_{false};
    int16_t xmap_[kMaxDstW];
    int emu_idx_{0};                 // touched only by the emulator task
    int disp_idx_{0};                // set by emu, read by disp (handoff via sem)
    volatile bool busy_{false};
  public:
    // The frame rate readout in the left margin: the emulator calls this
    // once per emulated frame; once a second the frames emulated (white)
    // and those the panel was sent (green) are drawn after the next push.
    void frame_done() {
      emu_n_++;
      uint32_t now = millis();
      if (!fps_t_) fps_t_ = now;
      if (now - fps_t_ < 1000) return;
      uint32_t shown = shown_n_;
      stat_[0] = (int16_t)emu_n_;
      stat_[1] = (int16_t)(shown - shown_last_);
      shown_last_ = shown;
      emu_n_ = 0;
      fps_t_ = now;
      stat_new_ = true;
    }
  private:
    SemaphoreHandle_t sem_{nullptr};
    TaskHandle_t task_{nullptr};
    uint8_t (*link_fn_)(){nullptr};
    uint8_t link_shown_{0};

    // The readout: 3x5 digits drawn 2x (the middle column 1px: 5px wide),
    // two lines, in the 11px left of the picture, 2px clear of it (as
    // SNES's, src/snes/snes_scene.h).
    void draw_fps() {
      static const uint8_t font[10][5] = {
        {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
        {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
      };
      stat_new_ = false;
      screen_->fillRect(0, 4, 11, 24, TFT_BLACK);
      for (int line = 0; line < 2; line++) {
        int v = stat_[line];
        if (v > 99) v = 99;
        if (v < 0) v = 0;
        uint16_t c = line ? TFT_GREEN : TFT_WHITE;
        for (int d = 0; d < 2; d++) {
          int digit = d ? v % 10 : v / 10;
          if (d == 0 && digit == 0) continue;
          for (int r = 0; r < 5; r++)
            for (int col = 0; col < 3; col++)
              if (font[digit][r] & (4 >> col))
                screen_->fillRect(d * 6 + (col ? col + 1 : 0), 4 + line * 14 + r * 2, col == 1 ? 1 : 2, 2, c);
        }
      }
    }

    void draw_link_mark() {
      uint8_t s = link_fn_();
      if (s == link_shown_) return;
      link_shown_ = s;
      // under the battery badge (20px high), one letter per line
      const int y = kGameBatteryY + 20 + 8;
      screen_->fillRect(kGameBatteryX, y, 9, 32, TFT_BLACK);
      if (!s) return;
      screen_->setTextDatum(TC_DATUM);
      screen_->setTextColor(s == 2 ? TFT_GREEN : TFT_DARKGREY, TFT_BLACK);
      for (int i = 0; i < 4; i++) {
        char c[2] = {"LINK"[i], 0};
        screen_->drawString(c, kGameBatteryX + 5, y + i * 8, 1);
      }
    }

    static void trampoline(void* p) { static_cast<FramePusher*>(p)->loop(); }

    void loop() {
      uint16_t row[kMaxDstW];
      for (;;) {
        xSemaphoreTake(sem_, portMAX_DELAY);
        const uint16_t* src = buf_[disp_idx_];
        screen_->setSwapBytes(false);

        if (!scale_) {
          screen_->pushImage(x_, y_, dw_, dh_, const_cast<uint16_t*>(src));
        } else {
          screen_->startWrite();
          screen_->setAddrWindow(SCREEN_X0 + x_, y_, dw_, dh_);   // raw: not through the viewport
          for (int oy = 0; oy < dh_; oy++) {
            const uint16_t* srow = src + (oy * sh_ / dh_) * sw_;
            for (int ox = 0; ox < dw_; ox++) row[ox] = srow[xmap_[ox]];
            screen_->pushPixels(row, dw_);
          }
          screen_->endWrite();
        }

        if (overlay_) overlay_->tick(*screen_, TFT_BLACK);
        if (power_) push_game_battery(battery_, *screen_, power_->status());
        if (link_fn_) draw_link_mark();
        shown_n_++;
        if (stat_new_ && x_ >= 11) draw_fps();
        busy_ = false;
      }
    }
};

} // namespace yomogame
