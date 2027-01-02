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
#include "lcd_dma.h"

namespace yomogame {

// Double-buffered frame handoff for the emulators. The emulator task renders
// into back() (src_w x src_h) then calls present(); a dedicated core-0 task
// sends it to the panel (optionally nearest-neighbour upscaled to dst_w x
// dst_h) and then draws the volume overlay, so the emulator never stalls on
// the display. Frames are dropped if the push can't keep up. With a
// power::Power, the battery badge is kept up to date beside the picture
// (battery_badge.h).
//
// Buffers hold big-endian RGB565, or with an indexed begin() palette
// indexes (bytes, a row every pitch bytes from offset), turned into colors
// as they are sent (the NES: its PPU draws indexes, and the emulator's task
// is spared the conversion). The picture goes out through spi_master with
// DMA (lcd_dma.h), in chunks of kRows rows built in two internal buffers,
// one filled while the other is sent: ~12ms for 256x240 at 80MHz, where
// TFT_eSPI's CPU-fed push took ~18. The rest (overlay, battery, marks) is
// drawn through TFT_eSPI afterwards.
class FramePusher {
  public:
    // Call once, on the task that will call present(). The whole panel is
    // cleared here so any border stays black.
    bool begin(TFT_eSPI& screen, volui::VolumeOverlay* overlay,
               int src_w, int src_h, int dst_w, int dst_h, int dst_x, int dst_y,
               power::Power* power = nullptr) {
      return begin_(screen, overlay, src_w, src_h, dst_w, dst_h, dst_x, dst_y, power, nullptr, 0, 0);
    }

    // Indexed: back() holds src_h rows of palette indexes, row y at
    // y * pitch + offset (room either side for a renderer that draws past
    // the edges); palette: 256 big-endian RGB565 colors, read as each frame
    // is sent (so a change shows with the next frame).
    bool begin_indexed(TFT_eSPI& screen, volui::VolumeOverlay* overlay,
                       int src_w, int src_h, int pitch, int offset, const uint16_t* palette,
                       int dst_x, int dst_y, power::Power* power = nullptr) {
      return begin_(screen, overlay, src_w, src_h, src_w, src_h, dst_x, dst_y, power, palette, pitch, offset);
    }

    // Optional: a small "LINK" mark under the battery badge, from fn's
    // answer each frame: 0 none, 1 searching (grey), 2 connected (green).
    void set_link_mark(uint8_t (*fn)()) { link_fn_ = fn; }

    // Waits until the display task has finished the last push: then the
    // calling task may draw on the panel itself (an in-game menu), as long
    // as it calls present() only once it is done.
    void wait_idle() { while (busy_) vTaskDelay(1); }

    // The buffer to render the next frame into (src_w x src_h).
    uint16_t* back() { return (uint16_t*)buf_[emu_idx_]; }
    // Indexed: the same, as bytes (row 0 at offset).
    uint8_t* back8() { return (uint8_t*)buf_[emu_idx_]; }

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
    static constexpr int kRows = 8;   // rows per DMA chunk
    volatile int16_t stat_[2]{0, 0};
    volatile bool stat_new_{false};
    volatile uint32_t shown_n_{0};
    uint32_t emu_n_{0}, shown_last_{0}, fps_t_{0};

    TFT_eSPI* screen_{nullptr};
    volui::VolumeOverlay* overlay_{nullptr};
    power::Power* power_{nullptr};
    BatteryBadge battery_{BatteryBadge::Layout::Column};
    void* buf_[2]{nullptr, nullptr};
    uint16_t* chunk_[2]{nullptr, nullptr};   // DMA buffers: kRows rows of dw_
    spi_transaction_t trans_[2];
    const uint16_t* palette_{nullptr};       // indexed: the colors
    int pitch_{0}, offset_{0};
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

    bool begin_(TFT_eSPI& screen, volui::VolumeOverlay* overlay,
                int src_w, int src_h, int dst_w, int dst_h, int dst_x, int dst_y,
                power::Power* power, const uint16_t* palette, int pitch, int offset) {
      screen_ = &screen;
      overlay_ = overlay;
      power_ = power;
      sw_ = src_w; sh_ = src_h;
      dw_ = dst_w; dh_ = dst_h; x_ = dst_x; y_ = dst_y;
      scale_ = (sw_ != dw_) || (sh_ != dh_);
      palette_ = palette;
      pitch_ = pitch; offset_ = offset;
      if (dw_ > kMaxDstW || (palette_ && scale_)) return false;

      size_t bytes = palette_ ? (size_t)pitch_ * sh_ + offset_ : (size_t)sw_ * sh_ * sizeof(uint16_t);
      for (int i = 0; i < 2; i++) {
        buf_[i] = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        chunk_[i] = (uint16_t*)heap_caps_malloc((size_t)kRows * dw_ * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!buf_[i] || !chunk_[i]) return false;
      }

      if (scale_)
        for (int ox = 0; ox < dw_; ox++) xmap_[ox] = (int16_t)(ox * sw_ / dw_);

      sem_ = xSemaphoreCreateBinary();
      if (!lcd_dma::begin(screen)) return false;   // clears the panel
      xTaskCreatePinnedToCore(trampoline, "fpush", 4096, this, 2, &task_, 0);
      return true;
    }

    // Rows [oy, oy + n) of the picture as sent, into out (big-endian).
    void fill(uint16_t* out, const void* src, int oy, int n) {
      for (int r = 0; r < n; r++, out += dw_) {
        int y = oy + r;
        if (palette_) {
          const uint8_t* in = (const uint8_t*)src + y * pitch_ + offset_;
          const uint16_t* pal = palette_;
          for (int x = 0; x < dw_; x += 4) {
            out[x] = pal[in[x]]; out[x + 1] = pal[in[x + 1]];
            out[x + 2] = pal[in[x + 2]]; out[x + 3] = pal[in[x + 3]];
          }
        } else if (scale_) {
          const uint16_t* in = (const uint16_t*)src + (y * sh_ / dh_) * sw_;
          for (int x = 0; x < dw_; x++) out[x] = in[xmap_[x]];
        } else {
          memcpy(out, (const uint16_t*)src + y * sw_, (size_t)dw_ * 2);
        }
      }
    }

    static void trampoline(void* p) { static_cast<FramePusher*>(p)->loop(); }

    void loop() {
      for (;;) {
        xSemaphoreTake(sem_, portMAX_DELAY);
        const void* src = buf_[disp_idx_];

        lcd_dma::window(x_, y_, x_ + dw_ - 1, y_ + dh_ - 1);
        int b = 0;
        for (int oy = 0; oy < dh_; oy += kRows) {
          int n = dh_ - oy < kRows ? dh_ - oy : kRows;
          if (lcd_dma::queued() == 2) lcd_dma::wait();   // chunk b's last transfer is done
          fill(chunk_[b], src, oy, n);
          lcd_dma::queue(&trans_[b], chunk_[b], n * dw_ * 2);
          b ^= 1;
        }
        lcd_dma::wait_all();
        lcd_dma::release();   // TFT_eSPI from here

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
