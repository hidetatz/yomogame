#pragma once

#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <stdlib.h>
#include <strings.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/stream_buffer.h>

#include <TFT_eSPI.h>

#include <audio.h>
#include <input.h>
#include <volume_overlay.h>

#include "../scene.h"
#include "../menu_ui.h"
#include "../frame_pusher.h"
#include "hw_config.h"
#include "nes_bridge.h"

// from the emulator core / bridge
extern "C" int nofrendo_main(int argc, char* argv[]);
extern "C" bool mmc_peek(int map_num);
void nes_bind_buttons(input::Buttons* b);

namespace yomogame {
namespace nes {

class NesScene;
static NesScene* g_active_nes = nullptr;

// A single scene: pick a ROM off the SD card, then run Nofrendo on a dedicated
// core-1 task. The emulator owns rendering/audio production; this scene wires it
// to the shell's screen, audio engine and volume overlay.
class NesScene : public Scene {
  public:
    void enter(Context& ctx) override {
      g_active_nes = this;
      screen_  = &ctx.screen;
      overlay_ = &ctx.overlay;
      nes_bind_buttons(&ctx.buttons);

      ctx.screen.fillScreen(TFT_BLACK);
      ctx.screen.setTextColor(TFT_WHITE, TFT_BLACK);
      ctx.screen.setTextDatum(MC_DATUM);

      if (!mount_sd()) {
        ctx.screen.drawString(sd_mount_error(), SCREEN_W / 2, SCREEN_H / 2, 1);
        state_ = State::DEAD;
        return;
      }
      scan_roms();
      if (rom_count_ == 0) {
        ctx.screen.drawString("NO .nes ON SD", SCREEN_W / 2, SCREEN_H / 2, 1);
        state_ = State::DEAD;
        return;
      }
      ui::MenuSound::get().attach(ctx.audio);   // the cursor sound while the list shows
      list_.begin(ctx.screen, ui::Sys::Nes, roms_[0], sizeof(roms_[0]), rom_count_, nullptr);

      selected_ = 0;
      dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::PICK;
    }

    Scene* tick(Context& ctx) override {
      switch (state_) {
        case State::PICK: if (Scene* s = tick_pick(ctx)) return s; break;
        case State::ERROR: tick_error(ctx); break;
        case State::RUN:  break;   // emulator task owns everything
        case State::DEAD: break;
      }
      return this;
    }

    void exit(Context& ctx) override {
      // Only reachable from PICK (B returns to the game-select screen); once
      // RUN starts the emulator task, this scene is never exited -- that task
      // cannot be safely stopped, so tear it down here first if that changes.
      ctx.audio.set_source(nullptr, nullptr);
      g_active_nes = nullptr;
    }

    bool owns_overlay() override { return state_ == State::RUN; }
    uint16_t overlay_bg() override { return state_ == State::RUN ? TFT_BLACK : list_.background(); }

    // --- bridge entry points (called from osd.cpp on the emulator task) ---

    uint16_t* emu_fb() { return pusher_.back(); }
    void blit(const uint16_t*) { pusher_.present(); }

    void audio_push(const int16_t* mono, int samples) {
      if (audio_ring_) {
        xStreamBufferSend(audio_ring_, mono, (size_t)samples * sizeof(int16_t), pdMS_TO_TICKS(20));
      }
    }

    void post_frame() {}   // overlay is drawn inside blit() (DMA ordering)

  private:
    enum class State { PICK, ERROR, RUN, DEAD };

    static constexpr int kMaxRoms = 24;
    // FAT long names are at most 255 chars, so every name fits whole (a
    // truncated name would open the wrong file).
    static constexpr int kNameMax = 256;

    // NES output is the full, uncropped 256x240 frame (see osd.cpp). If the
    // panel fits it (V2's 320x240), show it 1:1 centred; otherwise (V1's
    // 240x240) scale it down width-first, aspect-correct, letterboxed
    // top/bottom (240 * 240/256 = 225 tall).
    static constexpr int NESW = 256;
    static constexpr int NESH = 240;
    static constexpr bool kFits = SCREEN_W >= NESW && SCREEN_H >= NESH;
    static constexpr int OUTW = kFits ? NESW : SCREEN_W;
    static constexpr int OUTH = kFits ? NESH : OUTW * NESH / NESW;
    static constexpr int OFFX = (SCREEN_W - OUTW) / 2;   // V1: 0,  V2: 32
    static constexpr int OFFY = (SCREEN_H - OUTH) / 2;   // V1: 7,  V2: 0

    State state_{State::DEAD};
    TFT_eSPI* screen_{nullptr};
    volui::VolumeOverlay* overlay_{nullptr};

    char roms_[kMaxRoms][kNameMax];
    bool saves_[kMaxRoms]{};    // the ROM has a save on SD
    ui::RomList list_;
    ui::KeyRepeat key_up_, key_down_;
    int rom_count_{0};
    int selected_{0};
    bool dirty_{true};
    input::ButtonState prev_{};

    char rom_path_[kNameMax + 8];
    TaskHandle_t emu_task_{nullptr};
    StreamBufferHandle_t audio_ring_{nullptr};
    audio::Audio* audio_{nullptr};
    FramePusher pusher_;

    /* ---- SD ---- */

    bool mount_sd() {
      // SD card lives on its own dedicated SPI bus (see hw_config.h), separate
      // from the LCD's.
      return SD.begin(SD_CS, sd_spi_bus(), 10000000);
    }

    void scan_roms() {
      rom_count_ = ui::scan_roms("/nes", {".nes"}, roms_[0], sizeof(roms_[0]), kMaxRoms);
    }

    /* ---- PICK ---- */

    // Returns non-null to switch away (back to the game-select screen).
    Scene* tick_pick(Context& ctx) {
      if (dirty_) { list_.draw(selected_, ctx.power.status()); dirty_ = false; }

      input::ButtonState b = ctx.buttons.get();
      if (b.A && !prev_.A) {
        prev_ = b;
        snprintf(rom_path_, sizeof(rom_path_), "/nes/%s", roms_[selected_]);
        // Nofrendo just stops on a ROM it can't run, leaving the screen
        // black, so check the header here and say why instead.
        char err[48];
        if (check_rom(err, sizeof(err))) start_emu(ctx);
        else show_error(ctx, err);
        return nullptr;
      }
      if (b.B && !prev_.B) { return make_select_scene(); }
      // pressed: wraps around the ends; held: repeats, stopping at them
      int moved_from = selected_;
      selected_ = ui::list_move(selected_, rom_count_, key_up_, key_down_, b.UP, b.DOWN);
      if (selected_ != moved_from) ui::MenuSound::get().cursor();
      list_.select(selected_);
      list_.tick(millis(), ctx.power.status());
      prev_ = b;
      return nullptr;
    }

    /* ---- RUN ---- */

    // Reads the iNES header of rom_path_ and checks Nofrendo supports its
    // mapper. On failure, writes the reason to err.
    bool check_rom(char* err, size_t len) {
      uint8_t h[16];
      File f = SD.open(rom_path_);
      bool ok = f && f.read(h, sizeof(h)) == sizeof(h);
      if (f) f.close();
      if (!ok || memcmp(h, "NES\x1a", 4) != 0) {
        snprintf(err, len, "NOT AN iNES ROM");
        return false;
      }
      // Same rule as nes_rom.c: the high mapper nybble (byte 7) is used
      // unless bytes 7-15 are the "DiskDude!" junk some old dumps carry.
      int mapper = h[6] >> 4;
      if (memcmp(h + 7, "DiskDude!", 9) != 0) mapper |= h[7] & 0xF0;
      if (!mmc_peek(mapper)) {
        snprintf(err, len, "MAPPER %d NOT SUPPORTED", mapper);
        return false;
      }
      return true;
    }

    /* ---- ERROR ---- */

    void show_error(Context& ctx, const char* msg) {
      ui::message_screen(ctx.screen, ui::Sys::Nes, msg);
      state_ = State::ERROR;
    }

    // B goes back to the ROM list.
    void tick_error(Context& ctx) {
      input::ButtonState b = ctx.buttons.get();
      if (b.B && !prev_.B) { dirty_ = true; state_ = State::PICK; }
      prev_ = b;
    }

    void start_emu(Context& ctx) {
      audio_ = &ctx.audio;
      audio_ring_ = xStreamBufferCreate(8192, 1);   // ~185ms slack @22050
      ctx.audio.set_source(&NesScene::audio_fill, this);

      pusher_.begin(*screen_, overlay_, NESW, NESH, OUTW, OUTH, OFFX, OFFY, &ctx.power);   // core-0 display task
      state_ = State::RUN;

      // priority 2 so the emulator preempts the shell/volume tasks; it yields
      // via vTaskDelay(1) each frame in osd.cpp vid_flush.
      xTaskCreatePinnedToCore(&NesScene::emu_trampoline, "nes", 16384, this, 2, &emu_task_, 1);
    }

    static void emu_trampoline(void* param) {
      NesScene* self = static_cast<NesScene*>(param);
      char* argv[] = { (char*)"nes", (char*)"-sound", self->rom_path_ };
      nofrendo_main(3, argv);   // never returns
      vTaskDelete(nullptr);
    }

    // Runs on the core-0 audio task: drain the ring. On underrun hold the last
    // sample (softer than a hard drop to zero).
    static void audio_fill(void* ctx, int16_t* buf, int frames) {
      NesScene* self = static_cast<NesScene*>(ctx);
      size_t want = (size_t)frames * sizeof(int16_t);
      size_t got = self->audio_ring_
                     ? xStreamBufferReceive(self->audio_ring_, buf, want, 0)
                     : 0;
      int n = got / sizeof(int16_t);
      int16_t hold = n > 0 ? buf[n - 1] : self->last_sample_;
      for (int i = n; i < frames; i++) buf[i] = hold;
      self->last_sample_ = buf[frames - 1];
    }

    int16_t last_sample_{0};
};

} // namespace nes
} // namespace yomogame

// --- C bridge implementations (single TU: pulled in via yomogame.h) ---

extern "C" uint16_t* nes_framebuffer(void) {
  return yomogame::nes::g_active_nes ? yomogame::nes::g_active_nes->emu_fb() : nullptr;
}
extern "C" void nes_blit_frame(const uint16_t* fb) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->blit(fb);
}
extern "C" void nes_audio_push(const int16_t* mono, int samples) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->audio_push(mono, samples);
}
extern "C" void nes_post_frame(void) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->post_frame();
}
