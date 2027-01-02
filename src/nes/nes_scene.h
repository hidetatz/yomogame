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
#include "../snes/snes_link.h"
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
// to the shell's screen, audio engine and volume overlay, and runs the
// in-game menu (both volume buttons: two-player on and off).
class NesScene : public Scene {
  public:
    void enter(Context& ctx) override {
      g_active_nes = this;
      screen_  = &ctx.screen;
      overlay_ = &ctx.game_overlay;
      nes_bind_buttons(&ctx.buttons);
      buttons_ = &ctx.buttons;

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

    uint8_t* emu_fb() { return pusher_.back8(); }
    void frame_done() { pusher_.frame_done(); }   // the frame rate readout
    void blit() { pusher_.present(); }

    void audio_push(const int16_t* mono, int samples) {
      if (audio_ring_) {
        xStreamBufferSend(audio_ring_, mono, (size_t)samples * sizeof(int16_t), pdMS_TO_TICKS(20));
      }
    }

    void post_frame() {}   // overlay is drawn inside blit() (DMA ordering)

    /* ---- the in-game menu and two-player (snes_link.h) ----
     *
     * As SNES's: turned on from the menu on both devices running the same
     * game; once they have found each other, the host's cartridge RAM goes
     * across, both power the game on with it (nes_link_power_on: the same
     * way on both) and run in lockstep, each frame on the same two
     * controllers. Three things the single-player loop does by the clock
     * are fixed by the frame instead, so the two games stay the same: the
     * host decides which frames are drawn and sends it with its buttons
     * (kDrawBit; drawing decides sprite 0's hit, which the CPU reads), each
     * frame makes a set amount of sound (the APU's length counters move on
     * as it is made, and the CPU reads them), and the controllers are set
     * only from the session. The guest's own cartridge RAM comes back when
     * the session ends, the game powered on again. */
    int link_poll() {
      if (audio_->menu_generation() != menu_gen_) {
        run_menu();
        return resync_after_menu();
      }
      return in_session_ ? NES_LINK_SESSION : NES_LINK_NORMAL;
    }

    int link_frame_begin() {
      using namespace snes_link;
      uint32_t t0 = micros();
      if (submitted_ != sframe_) {
        uint16_t pad = (uint16_t)(nes_get_gamepad_state() & 0xff);
        if (host()) {
          // drawn when on time; when late, at least one in kMaxSkip + 1
          int32_t late = (int32_t)(t0 - next_us_);
          bool d = late < (int32_t)kFrameUs || plan_skipped_ >= kMaxSkip;
          plan_skipped_ = d ? 0 : plan_skipped_ + 1;
          if (d) pad |= kDrawBit;
        }
        submit(sframe_, pad);
        submitted_ = sframe_;
      }
      uint16_t p1, p2;
      bool waiting_shown = false;
      auto stop = [&](uint32_t waited) {
        if (audio_->menu_generation() != menu_gen_) return true;   // open it; this frame waits
        if (waited > 500000 && !waiting_shown) {   // the other side paused (its menu)
          waiting_shown = true;
          char msg[32];
          snprintf(msg, sizeof(msg), "WAITING FOR PLAYER %d...", host() ? 2 : 1);
          notice(msg, TFT_WHITE);
        }
        return false;
      };
      Wait w = inputs(sframe_, &p1, &p2, stop);
      next_us_ += micros() - t0;   // the other side sets the pace: not late by what we waited
      if (w == Wait::Stopped) return -1;
      if (w == Wait::Gone) { end_session(true); return -1; }
      osd_set_pads(p1 & 0xff, p2 & 0xff);
      return (p1 & kDrawBit) ? 1 : 0;   // the host's: player 1
    }

    void link_frame_end() {
      // 22050 Hz at 60 frames/s: 367 or 368 samples (the APU's tables count 367.5)
      mix_acc_ += AUDIO_RATE;
      int n = mix_acc_ / 60;
      mix_acc_ -= n * 60;
      osd_mix_frame(n);
      if (sframe_ % snes_link::kHashEvery == 0) snes_link::record_hash(sframe_, nes_link_state_hash());
      snes_link::check_hash();
      if (sframe_ % 600 == 0 && sframe_) snes_link::log_stats([](const char* f, auto... a) { Serial.printf(f, a...); }, 600);
      sframe_++;
      // 60 frames a second against the clock; more than 100ms behind, the
      // schedule starts over (a slowdown, not a fast-forward)
      next_us_ += kFrameUs;
      int32_t ahead = (int32_t)(next_us_ - micros());
      if (ahead > 0) {
        if (ahead > 2000) vTaskDelay(pdMS_TO_TICKS((ahead - 1000) / 1000));
        while ((int32_t)(next_us_ - micros()) > 0) {}
        since_yield_ = 0;
      } else {
        if (ahead < -100000) next_us_ = micros();
        if (++since_yield_ >= 8) { vTaskDelay(1); since_yield_ = 0; }
      }
    }

    bool in_session() const { return in_session_; }

  private:
    enum class State { PICK, ERROR, RUN, DEAD };

    static constexpr int kMaxRoms = 24;
    // FAT long names are at most 255 chars, so every name fits whole (a
    // truncated name would open the wrong file).
    static constexpr int kNameMax = 256;

    // NES output is the full, uncropped 256x240 frame (see osd.cpp), shown
    // 1:1 centred on the 320x240 panel.
    static constexpr int NESW = 256;
    static constexpr int NESH = 240;
    static constexpr int OUTW = NESW;
    static constexpr int OUTH = NESH;
    static constexpr int OFFX = (SCREEN_W - OUTW) / 2;   // 32
    static constexpr int OFFY = (SCREEN_H - OUTH) / 2;   // 0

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
    input::Buttons* buttons_{nullptr};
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
      // the ROM's hash, for two-player to find the same game: its size and
      // first 64KB (FNV-1a)
      rom_hash_ = 2166136261u ^ (uint32_t)(f ? f.size() : 0);
      if (ok) {
        for (int i = 0; i < 16; i++) rom_hash_ = (rom_hash_ ^ h[i]) * 16777619u;
        uint8_t buf[512];
        for (int left = 65536 - 16; left > 0;) {
          int n = f.read(buf, left < (int)sizeof(buf) ? left : (int)sizeof(buf));
          if (n <= 0) break;
          for (int i = 0; i < n; i++) rom_hash_ = (rom_hash_ ^ buf[i]) * 16777619u;
          left -= n;
        }
      }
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
      menu_gen_ = ctx.audio.menu_generation();
      audio_ring_ = xStreamBufferCreate(8192, 1);   // ~185ms slack @22050
      ctx.audio.set_source(&NesScene::audio_fill, this);

      // core-0 display task; the PPU's palette indexes, turned into colors there
      pusher_.begin_indexed(*screen_, overlay_, NESW, NESH, NES_FB_PITCH, NES_FB_OFFSET, osd_palette_be(),
                            OFFX, OFFY, &ctx.power);
      pusher_.set_link_mark(&link_mark);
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

    /* ---- two-player ---- */

    static constexpr int AUDIO_RATE = 22050;
    static constexpr uint32_t kFrameUs = 16667;
    static constexpr int kMaxSkip = 3;
    static constexpr uint16_t kDrawBit = 1 << 15;   // in the host's pad: draw this frame
    static constexpr int kSramMax = 0x2000;

    uint32_t rom_hash_{0};
    uint32_t menu_gen_{0};
    bool in_session_{false};
    uint32_t sframe_{0};                   // the session's frame
    uint32_t submitted_{UINT32_MAX};       // the session frame whose buttons went out
    int plan_skipped_{0};                  // host: frames planned undrawn in a row
    uint32_t next_us_{0};                  // when the next frame is due
    uint32_t mix_acc_{0};
    int since_yield_{0};
    uint8_t sram_sent_[kSramMax];          // host: the cartridge RAM as sent
    uint8_t sram_own_[kSramMax];           // guest: its own, back after the session

    // After the menu: a session's frame next if one runs (it may have just
    // begun), else on as before; either way not catching up the time it took.
    int resync_after_menu() {
      next_us_ = micros();
      return NES_LINK_RESYNC;
    }

    static uint8_t link_mark() {
      using snes_link::Phase;
      Phase ph = snes_link::phase();
      return ph == Phase::Session ? 2 : ph == Phase::Off ? 0 : 1;
    }

    // While two-player is on and no session runs: once paired, the host
    // sends its cartridge RAM; once it is across, the session begins. True
    // when it did.
    bool step_2p() {
      using namespace snes_link;
      snes_link::tick();
      if (!paired()) return false;
      if (host()) {
        if (phase() == Phase::Searching) {
          int size;
          uint8_t* ram = nes_link_sram(&size);
          if (size) memcpy(sram_sent_, ram, size);
          sync_begin(sram_sent_, size);
        }
        if (!sync_step()) return false;
      } else if (!sync_received()) {
        return false;
      }
      begin_session();
      return true;
    }

    void begin_session() {
      int size;
      uint8_t* ram = nes_link_sram(&size);
      if (size) {
        if (snes_link::host()) {
          memcpy(ram, sram_sent_, size);
        } else {
          memcpy(sram_own_, ram, size);
          uint32_t got = snes_link::rx_size();
          memcpy(ram, snes_link::rx_data(), (uint32_t)size < got ? size : got);
        }
      }
      nes_link_power_on(snes_link::session_id());
      xStreamBufferReset(audio_ring_);
      mix_acc_ = 0;
      plan_skipped_ = 0;
      sframe_ = 0;
      submitted_ = UINT32_MAX;
      snes_link::session_begin();
      in_session_ = true;
      // the game starts over on both: say so (the other side waits meanwhile)
      char msg[32];
      snprintf(msg, sizeof(msg), "YOU ARE PLAYER %d", snes_link::host() ? 1 : 2);
      notice(msg, TFT_GREEN, "THE GAME STARTS OVER");
      for (int i = 0; i < 75; i++) { snes_link::tick(); vTaskDelay(pdMS_TO_TICKS(20)); }
      next_us_ = micros();
    }

    // lost: the other side left (rather than us turning it off).
    void end_session(bool lost) {
      bool was_host = snes_link::host();
      snes_link::end();
      in_session_ = false;
      osd_set_pads(0, 0);
      if (!was_host) {   // our own cartridge again, from power-on
        int size;
        uint8_t* ram = nes_link_sram(&size);
        if (size) memcpy(ram, sram_own_, size);
        nes_link_power_on(esp_random());
      }
      Serial.printf("[nes2p] session over (%s)\n", lost ? "the other side left" : "turned off");
      if (lost) {
        notice(was_host ? "PLAYER 2 LEFT" : "PLAYER 1 LEFT", TFT_YELLOW);
        vTaskDelay(pdMS_TO_TICKS(2000));
      }
    }

    // A box over the picture: drawn whole in a sprite (box_frame, then its
    // text), then sent to the panel in one go (box_show) with the display
    // task idle, so it never shows half drawn (drawn on the panel bit by
    // bit, the menu flickered as the save's percentage went up); the next
    // frame sent covers it again.
    static constexpr int kBoxW = 224, kBoxH = 120;
    static constexpr int kBoxX = OFFX + (OUTW - kBoxW) / 2, kBoxY = OFFY + (OUTH - kBoxH) / 2;
    TFT_eSprite* box_{nullptr};

    bool box_frame(const char* title) {
      if (!box_) {
        box_ = new TFT_eSprite(screen_);
        if (!box_->createSprite(kBoxW, kBoxH)) { delete box_; box_ = nullptr; return false; }
      }
      TFT_eSprite& b = *box_;
      b.fillSprite(TFT_NAVY);
      b.drawRect(0, 0, kBoxW, kBoxH, TFT_WHITE);
      b.setTextDatum(MC_DATUM);
      b.setTextColor(TFT_YELLOW, TFT_NAVY);
      b.drawString(title, kBoxW / 2, 14, 2);
      return true;
    }

    void box_show() {
      pusher_.wait_idle();
      box_->pushSprite(kBoxX, kBoxY);
    }

    // A one-line message in a box (left, waiting for the other side).
    void notice(const char* msg, uint16_t color, const char* sub = nullptr) {
      if (!box_frame("2 PLAYER")) return;
      TFT_eSprite& b = *box_;
      b.setTextDatum(MC_DATUM);
      b.setTextColor(color, TFT_NAVY);
      b.drawString(msg, kBoxW / 2, kBoxH / 2 + (sub ? -4 : 6), 2);
      if (sub) {
        b.setTextColor(TFT_LIGHTGREY, TFT_NAVY);
        b.drawString(sub, kBoxW / 2, kBoxH / 2 + 20, 2);
      }
      box_show();
    }

    // The in-game menu (both volume buttons): two-player on and off. The
    // game is paused while it shows (in a session, the other side waits).
    void run_menu() {
      using namespace snes_link;
      menu_gen_ = audio_->menu_generation();
      int sel = 0;            // 0: two-player, 1: back to the game
      bool failed = false;    // Wi-Fi didn't start
      char shown[96] = "";
      input::ButtonState prev = buttons_->get();
      for (;;) {
        input::ButtonState b = buttons_->get();
        bool close = false;
        if (b.UP && !prev.UP && sel > 0) sel--;
        if (b.DOWN && !prev.DOWN && sel < 1) sel++;
        if (b.A && !prev.A) {
          if (sel == 1) close = true;
          else if (phase() == Phase::Off) failed = !snes_link::begin(rom_hash_, roms_[selected_], kSramMax);
          else if (in_session_) end_session(false);
          else snes_link::end();
        }
        if (b.B && !prev.B) close = true;
        if (audio_->menu_generation() != menu_gen_) { menu_gen_ = audio_->menu_generation(); close = true; }
        prev = b;
        if (close) break;
        if (in_session_) {
          snes_link::tick();   // the other side waits for us meanwhile: tell it we're here
          if (peer_gone()) end_session(true);
        } else if (phase() != Phase::Off && step_2p()) {
          break;   // the session begins: on with the game
        }

        Phase ph = phase();
        const char* status;
        char buf[40];
        uint16_t color = TFT_LIGHTGREY;
        if (failed) { status = "WI-FI FAILED"; color = TFT_RED; }
        else if (in_session_) { snprintf(buf, sizeof(buf), "YOU ARE PLAYER %d", host() ? 1 : 2); status = buf; color = TFT_GREEN; }
        else if (ph == Phase::Off) status = "OFF";
        else if (ph == Phase::Sync) {
          snprintf(buf, sizeof(buf), "%s SAVE %d%%", host() ? "SENDING" : "GETTING", (int)(sync_progress() * 100));
          status = buf;
        } else if (other_game()) {   // found one, but not in this game
          status = "SEARCHING... (OTHER GAME)";
          color = TFT_YELLOW;
        } else status = "SEARCHING...";
        char key[96];
        snprintf(key, sizeof(key), "%d|%d|%s", sel, ph != Phase::Off, status);
        if (strcmp(key, shown) != 0) {
          strcpy(shown, key);
          if (box_frame("2 PLAYER")) {
            TFT_eSprite& bx = *box_;
            bx.setTextDatum(ML_DATUM);
            bx.setTextColor(TFT_WHITE, TFT_NAVY);
            char row[32];
            snprintf(row, sizeof(row), "%s 2 PLAYER:  %s", sel == 0 ? ">" : " ", ph == Phase::Off ? "OFF" : "ON");
            bx.drawString(row, 14, 40, 2);
            bx.drawString(sel == 1 ? "> BACK TO GAME" : "  BACK TO GAME", 14, 62, 2);
            bx.setTextColor(color, TFT_NAVY);
            bx.drawString(status, 14, 88, 2);
            bx.setTextDatum(MC_DATUM);
            bx.setTextColor(TFT_LIGHTGREY, TFT_NAVY);
            bx.drawString("A: SELECT   B: BACK", kBoxW / 2, kBoxH - 10, 1);
            box_show();
          }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
      }
      // Closed before a session began: no more searching.
      if (!in_session_ && phase() != Phase::Off) snes_link::end();
      // don't hand the game the press that closed the menu
      for (input::ButtonState b = buttons_->get(); b.A || b.B; b = buttons_->get()) vTaskDelay(pdMS_TO_TICKS(10));
    }
};

} // namespace nes
} // namespace yomogame

// --- C bridge implementations (single TU: pulled in via yomogame.h) ---

extern "C" uint8_t* nes_framebuffer8(void) {
  return yomogame::nes::g_active_nes ? yomogame::nes::g_active_nes->emu_fb() : nullptr;
}
extern "C" void nes_blit_frame(void) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->blit();
}
extern "C" void nes_audio_push(const int16_t* mono, int samples) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->audio_push(mono, samples);
}
extern "C" int nes_link_poll(void) {
  return yomogame::nes::g_active_nes ? yomogame::nes::g_active_nes->link_poll() : NES_LINK_NORMAL;
}
extern "C" int nes_link_frame_begin(void) {
  return yomogame::nes::g_active_nes ? yomogame::nes::g_active_nes->link_frame_begin() : -1;
}
extern "C" void nes_link_frame_end(void) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->link_frame_end();
}
extern "C" int nes_link_in_session(void) {
  return yomogame::nes::g_active_nes && yomogame::nes::g_active_nes->in_session();
}
extern "C" void nes_frame_done(void) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->frame_done();
}
extern "C" void nes_post_frame(void) {
  if (yomogame::nes::g_active_nes) yomogame::nes::g_active_nes->post_frame();
}
