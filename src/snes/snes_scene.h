#pragma once

#include <Arduino.h>
#include <SD.h>
#include <LittleFS.h>
#include <FS.h>
#include <stdarg.h>
#include <stdlib.h>
#include <strings.h>
#include <esp_heap_caps.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <TFT_eSPI.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <soc/soc.h>

#include <audio.h>
#include <input.h>
#include <volume_overlay.h>

#include "../scene.h"
#include "../screen_area.h"
#include "../battery_badge.h"
#include "../menu_ui.h"
#include "../tetris/tetris_sound.h"
#include "../nes/hw_config.h"
#include "snescore.h"
#include "../link_test.h"
#include <freertos/stream_buffer.h>
#include "snes_link.h"

// Log output that never waits. The USB serial port counts as connected
// whenever the cable is in, even with no program reading it; then a write
// to the full TX buffer blocks for up to 100ms (a hitch every 5s from the
// frame-rate log), and Serial.flush() never returned on a cold boot. So a
// line goes out only if it fits the buffer right now, else it is dropped.
static void snes_write(const char* buf, int n) {
  if (n > 0 && Serial.availableForWrite() >= n) Serial.write((const uint8_t*)buf, n);
}

static void snes_logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void snes_logf(const char* fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  snes_write(buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
}

#ifdef SNES_PROFILE
extern "C" uint32_t s9x_prof_render, s9x_prof_apu;   // src/snes9x/yomo_prof.h
#endif

// The core's log lines.
extern "C" void snes_log(const char* line) { snes_write(line, strlen(line)); }

// --- core allocation hooks (src/snes9x/yomo_core.c), single TU via yomogame.h ---
//
// The core (snes9x, src/snes9x) asks for internal RAM for its hottest
// buffers (APU RAM, WRAM, the memory map, the render strips) and PSRAM for
// the rest (VRAM, tile cache, ROM, output frames). Whatever doesn't fit in
// internal RAM falls back to PSRAM (slower, still correct). Nothing is
// freed: the SNES scene runs until reset.
// kSnesReserve of internal RAM is always left over: SD writes (.srm saves)
// and the drivers need it after the core is up (the scene's task stacks are
// taken before the core: SnesScene::task_mem_alloc).
// It is 52KB: two-player can start Wi-Fi at any time (snes_link.h), which
// takes ~21KB and needs ~25KB more free to work. (With 6KB, Panel de Pon
// left 27KB: Wi-Fi didn't start, ESP_ERR_NO_MEM.)
#if defined(LINK_TEST) && defined(LINK_RESERVE_KB)
static constexpr size_t kSnesReserve = LINK_RESERVE_KB * 1024;   // Wi-Fi's working memory
#else
static constexpr size_t kSnesReserve = 52 * 1024;
#endif

extern "C" void* snes_alloc_fast(size_t n) {
  if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= n + kSnesReserve) {
    void* p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p) return p;
  }
  snes_logf("[snes] %u bytes fell back to PSRAM\n", (unsigned)n);
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void* snes_alloc_slow(size_t n) {
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}


namespace yomogame {
namespace snes {

// spi_master pre-transfer callback (ISR) for the LCD: D/C from t->user,
// 0 = command, 1 = data. (A plain static function: IRAM_ATTR on an inline
// class member trips the linker's literal placement.)
static void IRAM_ATTR snes_lcd_pre_cb(spi_transaction_t* t) {
  gpio_set_level((gpio_num_t)TFT_DC, (int)(intptr_t)t->user);
}

// Pick a .sfc/.smc ROM from SD /snes/, then run the SNES core (snes9x,
// src/snes9x): emulation (CPU, SPC700 and rendering) on a core-1 task paced
// to 60 frames a second, drawing every other frame (30fps; more are skipped
// while it runs late); the frames go to the LCD with DMA from a core-0
// display task, and the audio is mixed on core 0 by the audio task itself
// (snescore_mix_mono), from the DSP's state at that moment.
//
// Buttons: yomogame has A, B, START, SELECT and the d-pad. A/B are the
// SNES's B/Y (the face buttons most games lean on: jump and run/attack).
// With SELECT held: A = SNES A, B = SNES X, LEFT/RIGHT = L/R. SELECT pressed
// and released on its own is the SNES's SELECT.
class SnesScene : public Scene {
  public:
    void enter(Context& ctx) override {
      screen_  = &ctx.screen;
      overlay_ = &ctx.overlay;
      buttons_ = &ctx.buttons;
      audio_ = &ctx.audio;
      power_ = &ctx.power;

      TFT_eSPI& s = ctx.screen;
      s.fillScreen(TFT_BLACK);
      s.setTextColor(grey(s), TFT_BLACK);
      s.setTextDatum(MC_DATUM);

      if (!SD.begin(SD_CS, sd_spi_bus(), 10000000)) {
        s.drawString(sd_mount_error(), SCREEN_W / 2, SCREEN_H / 2, 1);
        state_ = State::DEAD;
        return;
      }
      scan_roms();
      if (rom_count_ == 0) {
        s.drawString("NO .sfc/.smc IN /snes ON SD", SCREEN_W / 2, SCREEN_H / 2, 1);
        state_ = State::DEAD;
        return;
      }
      ui::MenuSound::get().attach(ctx.audio);   // the cursor sound while the list shows
      list_.begin(ctx.screen, ui::Sys::Snes, roms_[0], sizeof(roms_[0]), rom_count_, saves_);
      selected_ = 0;
      dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::PICK;
#ifdef SNES_AUTOSTART
      // development: start the named ROM straight away (env:v2-snes-dev)
      for (int i = 0; i < rom_count_; i++) snes_logf("[snes] rom: %s\n", roms_[i]);
      for (int i = 0; i < rom_count_; i++) {
        if (strcmp(roms_[i], SNES_AUTOSTART) == 0) { selected_ = i; start(ctx); break; }
      }
#endif
    }

    Scene* tick(Context& ctx) override {
      switch (state_) {
        case State::PICK: if (Scene* s = tick_pick(ctx)) return s; break;
        case State::ERROR: tick_error(ctx); break;
        case State::RUN:
        case State::DEAD: break;
      }
      return this;
    }

    void exit(Context& ctx) override {
      // Only reachable before RUN (B on the ROM list); the emulation tasks
      // can't be stopped, so the scene never leaves once a game runs.
      ctx.audio.set_source(nullptr, nullptr);
    }

    bool owns_overlay() override { return state_ == State::RUN; }
    uint16_t overlay_bg() override { return state_ == State::RUN ? TFT_BLACK : list_.background(); }

  private:
    enum class State { PICK, ERROR, RUN, DEAD };

    static constexpr int kW = SNESCORE_W;               // 256
    static constexpr int kOffX = (SCREEN_W - kW) / 2;    // 32
    static constexpr int kMaxRoms = 24;
    static constexpr int kNameMax = 256;                 // FAT long names fit whole
    static constexpr int kLcdRows = 8;                   // LCD DMA chunk: 8 lines (4KB)
    static constexpr int kOutRate = 22050;               // audio engine rate (mono)
    static constexpr uint32_t kFrameUs = 16639;          // NTSC: 60.099 frames/s
    static constexpr int kMaxSkip = 3;                   // frames skipped in a row at most

    State state_{State::DEAD};
    TFT_eSPI* screen_{nullptr};
    volui::VolumeOverlay* overlay_{nullptr};
    input::Buttons* buttons_{nullptr};
    audio::Audio* audio_{nullptr};
    power::Power* power_{nullptr};

    char roms_[kMaxRoms][kNameMax];
    bool saves_[kMaxRoms]{};    // the ROM has a save on SD
    ui::RomList list_;
    ui::KeyRepeat key_up_, key_down_;
    int rom_count_{0};
    int selected_{0};
    bool dirty_{true};
    input::ButtonState prev_{};
    char rom_path_[kNameMax + 8]{};
    char srm_path_[kNameMax + 8]{};

    // emulation task (core 1)
    TaskHandle_t emu_task_{nullptr};
    uint32_t run_index_{0};
    volatile bool running_{false};   // audio: mix from the core
    bool select_alone_{false};
    int select_tap_frames_{0};
    uint32_t sram_seen_{0}, sram_saved_{0};

    // display task (core 0): one frame at a time, handed over by the emulation
    TaskHandle_t disp_task_{nullptr};
    TaskHandle_t gfx_task_{nullptr};
    const uint16_t* disp_src_{nullptr};
    int disp_h_{0};
    volatile bool disp_busy_{false};
    volatile uint32_t disp_us_{0}, disp_frames_{0};   // for log_perf
    uint32_t shown_total_{0};                          // frames sent to the LCD
    int fps_drawn_[2]{-1, -1};                         // what the readout shows
    volatile int disp_lit_{0};
    int shown_h_{0};

    /* ---- ROM list ---- */

    void scan_roms() {
      rom_count_ = ui::scan_roms("/snes", {".sfc", ".smc"}, roms_[0], sizeof(roms_[0]), kMaxRoms, saves_, ".srm");
    }

    Scene* tick_pick(Context& ctx) {
      if (dirty_) { list_.draw(selected_, ctx.power.status()); dirty_ = false; }
      input::ButtonState b = ctx.buttons.get();
      if (b.A && !prev_.A) {
        prev_ = b;
        start(ctx);
        return nullptr;
      }
      if (b.B && !prev_.B) return make_select_scene();
      // pressed: wraps around the ends; held: repeats, stopping at them
      int moved_from = selected_;
      selected_ = ui::list_move(selected_, rom_count_, key_up_, key_down_, b.UP, b.DOWN);
      if (selected_ != moved_from) ui::MenuSound::get().cursor();
      list_.select(selected_);
      list_.tick(millis(), ctx.power.status());
      prev_ = b;
      return nullptr;
    }

    // The SNES theme's grey (src/menu_ui.h has the rest).
    static uint16_t grey(TFT_eSPI& s)      { return s.color565(170, 170, 178); }

    void show_error(TFT_eSPI& s, const char* msg) {
      ui::message_screen(s, ui::Sys::Snes, msg);
      state_ = State::ERROR;
    }

    void tick_error(Context& ctx) {
      input::ButtonState b = ctx.buttons.get();
      if (b.B && !prev_.B) { dirty_ = true; state_ = State::PICK; }
      prev_ = b;
    }

    /* ---- start ---- */

    static void check_heap(const char* when) {
#ifdef SNES_AUTOSTART
      bool ok = heap_caps_check_integrity_all(true);
      // (no Serial.flush: on a cold boot with no program reading the USB
      // serial port it never returned)
      snes_logf("[snes] heap %s: %s\n", when, ok ? "ok" : "CORRUPT");
#endif
    }

    static void log_heap(const char* when) {
      snes_logf("[snes] %s: internal free %u (largest %u), psram free %u\n", when,
                    heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                    heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                    heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }

    // development builds: trace the first few frames
    static void trace(const char* what, uint32_t n) {
#ifdef SNES_AUTOSTART
      if (n < 3) { snes_logf("[snes] %s %u\n", what, (unsigned)n); }
#endif
    }

    void start(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      snprintf(rom_path_, sizeof(rom_path_), "/snes/%s", roms_[selected_]);
      snprintf(srm_path_, sizeof(srm_path_), "/snes/%s", roms_[selected_]);
      strcpy(srm_path_ + strlen(srm_path_) - 4, ".srm");

      s.fillScreen(TFT_BLACK);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(grey(s), TFT_BLACK);
      s.drawString("LOADING...", SCREEN_W / 2, SCREEN_H / 2, 2);

      // the ROM first (PSRAM), then the emulation's internal RAM
      File f = SD.open(rom_path_);
      if (!f) { show_error(s, "CANNOT OPEN ROM"); return; }
      size_t len = f.size();
      uint8_t* rom = (uint8_t*)heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!rom) { f.close(); show_error(s, "ROM TOO LARGE"); return; }
      for (size_t off = 0; off < len;) {
        int n = f.read(rom + off, len - off < 32768 ? len - off : 32768);
        if (n <= 0) { f.close(); free(rom); show_error(s, "ROM READ ERROR"); return; }
        off += n;
      }
      f.close();

      ::Sound::wait_loaded();   // Tetris's sound preload reads LittleFS: let it finish first
      LittleFS.end();   // mounted for the boot chime; this scene never returns
      // The LCD's DMA buffers first: the core takes all the internal RAM it can.
#ifdef LINK_TEST
      link_test::begin(snes_logf);   // Wi-Fi takes its internal RAM before the core
#endif
      // two-player pairs only with the same ROM
      rom_hash_ = 2166136261u;
      for (size_t i = 0; i + 4 <= len; i += 4) rom_hash_ = (rom_hash_ ^ *(const uint32_t*)(rom + i)) * 16777619u;
      if (!lcd_alloc()) { show_error(s, "NO DISPLAY MEMORY"); return; }
      // The tasks' stacks too, before the core takes what is left: made
      // after it, a stack could find no block big enough in fragmented
      // internal RAM (after Tetris had been opened, the save task's didn't;
      // the error screen then drew over the running display task's SPI).
      if (!task_mem_alloc()) { show_error(s, "OUT OF MEMORY"); return; }
      log_heap("before core");
      check_heap("before init");
      snescore_set_audio_rate(kOutRate);
      if (!snescore_init()) { show_error(s, "OUT OF MEMORY"); return; }
      check_heap("after init");
      if (!snescore_load_owned(rom, (int)len)) { show_error(s, "UNSUPPORTED ROM"); return; }
      check_heap("after load");
      load_sram();
      check_heap("after sram");
      int sram_size;
      if (snescore_sram(&sram_size)) sram_copy_ = (uint8_t*)heap_caps_malloc(sram_size, MALLOC_CAP_SPIRAM);
      // two-player: the sound ring (mixed by the emulation while in a
      // session) and the save as it was when the host sent it
      {
        uint8_t* mem = (uint8_t*)heap_caps_malloc(kRingBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ring_ = mem ? xStreamBufferCreateStatic(kRingBytes, 1, mem, &ring_ctl_) : nullptr;
        if (sram_size) sram_sent_ = (uint8_t*)heap_caps_malloc(sram_size, MALLOC_CAP_SPIRAM);
        if (!ring_ || (sram_size && !sram_sent_)) { show_error(s, "OUT OF MEMORY"); return; }
      }
      log_heap("after core");
#ifdef SNES_2P
      want_2p_ = true;   // development: two-player on from the start
#endif

      s.fillScreen(TFT_BLACK);
      vol_seq_ = audio_->volume_generation();   // the bar shows on changes from here
      state_ = State::RUN;
      running_ = true;
      ctx.audio.set_source(&SnesScene::audio_fill, this);

      // Core 0 helps draw: each block of lines is shared out between the
      // cores in strip-sized chunks (src/snes9x/gfx.c). Below the display
      // task (which only refills its DMA buffers between waits: below the
      // helper, the LCD fell to ~20fps) and audio.
      void* helper = snescore_async_enable();
      gfx_task_ = xTaskCreateStaticPinnedToCore([](void* h) { snescore_async_worker(h); }, "snesgfx", kStack[0], helper, 4,
                                                task_mem_[0].stack, task_mem_[0].tcb, 0);
      disp_task_ = xTaskCreateStaticPinnedToCore(&SnesScene::disp_trampoline, "snesdisp", kStack[1], this, 5,
                                                 task_mem_[1].stack, task_mem_[1].tcb, 0);
      emu_task_ = xTaskCreateStaticPinnedToCore(&SnesScene::emu_trampoline, "snes", kStack[2], this, 2,
                                                task_mem_[2].stack, task_mem_[2].tcb, 1);
      save_task_ = xTaskCreateStaticPinnedToCore(&SnesScene::save_trampoline, "snessave", kStack[3], this, 1,
                                                 task_mem_[3].stack, task_mem_[3].tcb, 0);
      log_heap("running");
    }

    /* ---- two-player (snes_link.h) ----
     *
     * Turned on from the menu on both devices running the same game. Once
     * they have found each other, the host's save goes across, both reset
     * the game with it and run in lockstep: from then on the game's state
     * must follow from the two controllers alone, so nothing else may touch
     * it. The sound is mixed on the emulation task at each frame's end (the
     * mixer updates DSP registers the sound CPU reads, ENDX/ENVX/OUTX; mixed
     * by the audio task in real time, they would differ between the two
     * devices), and both draw the same frames, as the host decides (drawing
     * sets the sprite range/time-over flags the CPU can read).
     *
     * The host saves to its own .srm as usual. The guest never does while
     * the host's save is in its cart RAM: when the session ends, its game
     * starts over from power-on with its own save again. */
    StreamBufferHandle_t ring_{nullptr};
    StaticStreamBuffer_t ring_ctl_;
    static constexpr size_t kRingBytes = 8192;   // ~185ms of 22050Hz mono
    int16_t mix_buf_[400];
    uint32_t mix_acc_{0};
    int plan_skipped_{1};                        // host: frames planned undrawn in a row
    static constexpr uint16_t kDrawBit = 1 << 15;   // in the host's pad: draw this frame
    uint32_t rom_hash_{0};
    uint8_t* sram_sent_{nullptr};                // host: the save as sent
    volatile bool mix_on_emu_{false};            // audio: from the ring, not the mixer
    volatile bool save_ok_{true};                // the save task may write the .srm
    bool in_session_{false};
    bool want_2p_{false};
    uint32_t sframe_{0};                         // the session's frame
    uint32_t submitted_{UINT32_MAX};             // the session frame whose buttons went out
    uint32_t menu_gen_{0};

    // Emulation task, after each session frame: this frame's share of the
    // sound (22050Hz at 60.099 frames/s: 366 or 367 samples), into the ring.
    void mix_frame_2p() {
      mix_acc_ += kOutRate * 1000;
      int n = mix_acc_ / 60099;
      mix_acc_ -= n * 60099;
      snescore_mix_mono(mix_buf_, n);
      xStreamBufferSend(ring_, mix_buf_, n * sizeof(int16_t), 0);   // full (we ran ahead): dropped
    }

    // Emulation task, while two-player is on and no session runs: once
    // paired, the host sends its save; once it is across, the session
    // begins. True when it did.
    bool step_2p() {
      using namespace snes_link;
      snes_link::tick();
      if (!paired()) return false;
      if (host()) {
        if (phase() == Phase::Searching) {
          int size;
          uint8_t* ram = snescore_sram(&size);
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
      mix_on_emu_ = true;
      vTaskDelay(pdMS_TO_TICKS(30));   // let a mix the audio task has begun finish
      int size;
      uint8_t* ram = snescore_sram(&size);
      if (snes_link::host()) {
        if (size) memcpy(ram, sram_sent_, size);
      } else {
        save_ok_ = false;
        if (size) memcpy(ram, snes_link::rx_data(), (uint32_t)size < snes_link::rx_size() ? size : snes_link::rx_size());
      }
      snescore_reset();
      xStreamBufferReset(ring_);
      mix_acc_ = 0;
      plan_skipped_ = 1;
      sframe_ = 0;
      submitted_ = UINT32_MAX;
      snes_link::session_begin();
      in_session_ = true;
      // the game starts over on both: say so (the other side waits meanwhile)
      char msg[32];
      snprintf(msg, sizeof(msg), "YOU ARE PLAYER %d", snes_link::host() ? 1 : 2);
      notice(msg, TFT_GREEN, "THE GAME STARTS OVER");
      for (int i = 0; i < 75; i++) { snes_link::tick(); vTaskDelay(pdMS_TO_TICKS(20)); }
    }

    // lost: the other side left (rather than us turning it off).
    void end_session(bool lost) {
      bool was_host = snes_link::host();
      snes_link::end();
      in_session_ = false;
      if (!was_host) {   // our own cartridge again: its save, from power-on
        load_sram();
        snescore_reset();
        save_ok_ = true;
      }
      mix_on_emu_ = false;
      snes_logf("[snes2p] session over (%s)\n", lost ? "the other side left" : "turned off");
      if (lost) {
        notice(was_host ? "PLAYER 2 LEFT" : "PLAYER 1 LEFT", TFT_YELLOW);
        vTaskDelay(pdMS_TO_TICKS(2000));
      }
    }

    // A box over the picture: the latest frame with the box drawn on it,
    // sent as a frame of its own (the LCD is the display task's).
    static constexpr int kBoxW = 224, kBoxH = 120;
    TFT_eSprite* box_{nullptr};
    uint16_t* over_base_{nullptr};
    uint16_t* over_frame_{nullptr};
    int over_h_{224};

    // Snapshot of the picture to draw over: once per menu or notice.
    bool overlay_begin() {
      if (!box_) {
        box_ = new TFT_eSprite(screen_);
        if (!box_->createSprite(kBoxW, kBoxH)) { delete box_; box_ = nullptr; return false; }
      }
      size_t bytes = (size_t)kW * SNESCORE_H * 2;
      if (!over_base_) over_base_ = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!over_frame_) over_frame_ = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!over_base_ || !over_frame_) return false;
      over_h_ = snescore_frame(over_base_);
      return true;
    }

    // The box (drawn in box_) over the snapshot, to the panel.
    void overlay_show() {
      memcpy(over_frame_, over_base_, (size_t)kW * over_h_ * 2);
      const uint16_t* px = (const uint16_t*)box_->getPointer();   // big-endian
      int x0 = (kW - kBoxW) / 2, y0 = (over_h_ - kBoxH) / 2;
      for (int y = 0; y < kBoxH; y++) {
        uint16_t* dst = over_frame_ + (y0 + y) * kW + x0;
        for (int x = 0; x < kBoxW; x++) { uint16_t v = px[y * kBoxW + x]; dst[x] = (uint16_t)((v << 8) | (v >> 8)); }
      }
      while (disp_busy_) vTaskDelay(1);
      disp_src_ = over_frame_;
      disp_h_ = over_h_;
      disp_busy_ = true;
      xTaskNotifyGive(disp_task_);
    }

    void box_frame(const char* title) {
      TFT_eSprite& b = *box_;
      b.fillSprite(TFT_NAVY);
      b.drawRect(0, 0, kBoxW, kBoxH, TFT_WHITE);
      b.setTextDatum(MC_DATUM);
      b.setTextColor(TFT_YELLOW, TFT_NAVY);
      b.drawString(title, kBoxW / 2, 14, 2);
    }

    // A one-line message in a box (left, waiting for the other side).
    void notice(const char* msg, uint16_t color, const char* sub = nullptr) {
      if (!overlay_begin()) return;
      box_frame("2 PLAYER");
      box_->setTextDatum(MC_DATUM);
      box_->setTextColor(color, TFT_NAVY);
      box_->drawString(msg, kBoxW / 2, kBoxH / 2 + (sub ? -4 : 6), 2);
      if (sub) {
        box_->setTextColor(TFT_LIGHTGREY, TFT_NAVY);
        box_->drawString(sub, kBoxW / 2, kBoxH / 2 + 20, 2);
      }
      overlay_show();
    }

    // The in-game menu (both volume buttons): two-player on and off. The
    // game is paused while it shows (in a session, the other side waits).
    void run_menu() {
      using namespace snes_link;
      menu_gen_ = audio_->menu_generation();
      if (!overlay_begin()) return;
      int size;
      snescore_sram(&size);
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
          else if (phase() == Phase::Off) failed = !snes_link::begin(rom_hash_, roms_[selected_], size);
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
          status = "SEARCHING... (OTHER GAME NEARBY)";
          color = TFT_YELLOW;
        } else status = "SEARCHING...";
        char key[96];
        snprintf(key, sizeof(key), "%d|%d|%s", sel, ph != Phase::Off, status);
        if (strcmp(key, shown) != 0) {
          strcpy(shown, key);
          box_frame("2 PLAYER");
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
          overlay_show();
        }
        vTaskDelay(pdMS_TO_TICKS(20));
      }
      // Closed before a session began: no more searching.
      if (!in_session_ && phase() != Phase::Off) snes_link::end();
      // don't hand the game the press that closed the menu
      for (input::ButtonState b = buttons_->get(); b.A || b.B; b = buttons_->get()) vTaskDelay(pdMS_TO_TICKS(10));
    }

    // The scene's tasks, made from memory taken up front (task_mem_alloc):
    // the render helper, display, emulation and save tasks. Stack sizes
    // (bytes) are the dev build's measured use plus margin; the save task
    // writes .srm saves to SD.
    static constexpr uint32_t kStack[4] = {3072, 2560, 6144, 4096};   // emu: + the menu, the two-player wait
    struct TaskMem { StackType_t* stack; StaticTask_t* tcb; };
    TaskMem task_mem_[4]{};

    bool task_mem_alloc() {
      for (int i = 0; i < 4; i++) {
        task_mem_[i].stack = (StackType_t*)heap_caps_malloc(kStack[i], MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        task_mem_[i].tcb = (StaticTask_t*)heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!task_mem_[i].stack || !task_mem_[i].tcb) return false;
      }
      return true;
    }

    /* ---- battery-backed SRAM ---- */

    static uint32_t crc32(const uint8_t* p, int n) {
      uint32_t c = 0xffffffffu;
      while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
      }
      return ~c;
    }

    void load_sram() {
      int size;
      uint8_t* ram = snescore_sram(&size);
      if (!ram) return;
      File f = SD.open(srm_path_);
      if (f) {
        if ((int)f.size() == size) f.read(ram, size);
        f.close();
      }
      sram_seen_ = sram_saved_ = crc32(ram, size);
    }

    // Saving runs on its own task, on core 0 at the lowest priority, off the
    // emulation: some games write the SRAM all the time (Kamaitachi no Yoru
    // on nearly every page, Zelda on each letter of a name), and an SD write
    // (~100-300ms) on the emulation's task stalled it each time.
    // Once a second: write the SRAM out once it has changed and then stayed
    // the same for a second (games write it in bursts). It is read while the
    // emulation runs, so what is written is a copy, and only if the copy is
    // still what was seen a second before (not caught mid-write).
    uint8_t* sram_copy_{nullptr};
    TaskHandle_t save_task_{nullptr};

    static void save_trampoline(void* p) { static_cast<SnesScene*>(p)->save_loop(); }

    void save_loop() {
      int size;
      uint8_t* ram = snescore_sram(&size);
      if (!ram || !sram_copy_) vTaskDelete(nullptr);
#ifdef LINK_AUTOPRESS
      vTaskDelete(nullptr);   // measurement builds press buttons by themselves: keep the SD's saves untouched
#endif
      for (int sec = 0;; sec++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        uint32_t c = crc32(ram, size);
        if (!save_ok_) { sram_seen_ = c; continue; }   // two-player guest: the host's save, not ours
#ifdef SNES_AUTOSTART
        // development: exercise the save path once (writes what was loaded)
        if (sec == 5) sram_saved_ = ~c, sram_seen_ = c;
#endif
        if (c != sram_saved_ && c == sram_seen_) {
          memcpy(sram_copy_, ram, size);
          if (crc32(sram_copy_, size) == c) {
            uint32_t t0 = millis();
            File f = SD.open(srm_path_, FILE_WRITE);
            bool ok = f && f.write(sram_copy_, size) == (size_t)size;
            if (f) f.close();
            if (ok) sram_saved_ = c;
            snes_logf("[snes] save %s (%d bytes, %u ms): %s\n", srm_path_, size, (unsigned)(millis() - t0), ok ? "ok" : "FAILED");
          }
        }
        sram_seen_ = c;
      }
    }

    /* ---- emulation (core 1) ---- */

    static void emu_trampoline(void* p) { static_cast<SnesScene*>(p)->emu_loop(); }

    uint16_t read_pad() {
      input::ButtonState b = buttons_->get();
      uint16_t pad = 0;
      if (b.SELECT) {
        if (b.A) pad |= PAD_A;
        if (b.B) pad |= PAD_X;
        if (b.LEFT) pad |= PAD_L;
        if (b.RIGHT) pad |= PAD_R;
        if (b.UP) pad |= PAD_UP;
        if (b.DOWN) pad |= PAD_DOWN;
        if (b.A || b.B || b.LEFT || b.RIGHT || b.UP || b.DOWN || b.START) select_alone_ = false;
      } else {
        if (b.A) pad |= PAD_B;
        if (b.B) pad |= PAD_Y;
        if (b.LEFT) pad |= PAD_LEFT;
        if (b.RIGHT) pad |= PAD_RIGHT;
        if (b.UP) pad |= PAD_UP;
        if (b.DOWN) pad |= PAD_DOWN;
        if (select_alone_) select_tap_frames_ = 4;   // SELECT released on its own
        select_alone_ = false;
      }
      if (b.SELECT && !select_held_) select_alone_ = true;
      select_held_ = b.SELECT;
      if (b.START) pad |= PAD_START;
      if (select_tap_frames_ > 0) { pad |= PAD_SELECT; select_tap_frames_--; }
#ifdef LINK_AUTOPRESS
      // measurement builds: get past title screens into play without anyone
      // at the buttons (START, A, START, A, A at 6/9/12/15/18s, 6 frames each)
      {
        static const uint32_t at[] = {360, 540, 720, 900, 1080};
        static const uint16_t key[] = {PAD_START, PAD_A, PAD_START, PAD_A, PAD_A};
        for (int i = 0; i < 5; i++)
          if (run_index_ >= at[i] && run_index_ < at[i] + 6) pad |= key[i];
      }
#endif
      return pad;
    }
    bool select_held_{false};

    // 60 frames a second against the clock: a frame that ends early waits
    // for its slot; one that ends late is followed by the next straight
    // away (and the frames after it skip drawing, kMaxSkip in a row at
    // most, until it has caught up). More than 100ms behind, the schedule is
    // reset rather than caught up with (slowdown, not a fast-forward).
    void emu_loop() {
      uint32_t next = micros();
      int skipped = 1;       // frames not drawn since the last drawn one
      int since_yield = 0;
      for (;;) {
        // the menu (both volume buttons), and two-player on by itself in
        // development builds (SNES_2P: no one opens the menu)
        if (audio_->menu_generation() != menu_gen_) { run_menu(); next = micros(); }
        if (want_2p_) {
          want_2p_ = false;
          int size;
          snescore_sram(&size);
          snes_link::begin(rom_hash_, roms_[selected_], size);
        }
        if (!in_session_ && snes_link::phase() != snes_link::Phase::Off) step_2p();

        uint32_t t0 = micros();
        uint32_t tw = 0;   // two-player: waiting for the other side's buttons
        bool draw;
        if (in_session_) {
          // The host (player 1) also decides which frames are drawn, with
          // the single-player rule below, and sends it with its buttons
          // (kDrawBit): both sides then draw the same frames.
          if (submitted_ != sframe_) {
            uint16_t pad = read_pad();
            if (snes_link::host()) {
              int32_t late = (int32_t)(t0 - next);
              bool d = plan_skipped_ >= 1 && (late < (int32_t)kFrameUs || plan_skipped_ >= kMaxSkip);
              plan_skipped_ = d ? 0 : plan_skipped_ + 1;
              if (d) pad |= kDrawBit;
            }
            snes_link::submit(sframe_, pad);
            submitted_ = sframe_;
          }
          uint16_t p1, p2;
          bool waiting_shown = false;
          auto stop = [&](uint32_t waited) {
            if (audio_->menu_generation() != menu_gen_) return true;   // open it; this frame waits
            if (waited > 500000 && !waiting_shown) {   // the other side paused (its menu)
              waiting_shown = true;
              char msg[32];
              snprintf(msg, sizeof(msg), "WAITING FOR PLAYER %d...", snes_link::host() ? 2 : 1);
              notice(msg, TFT_WHITE);
            }
            return false;
          };
          snes_link::Wait w = snes_link::inputs(sframe_, &p1, &p2, stop);
          tw = micros() - t0;
          t0 += tw;
          next += tw;   // the other side sets the pace: not late by what we waited for it
          if (w == snes_link::Wait::Stopped) continue;
          if (w == snes_link::Wait::Gone) { end_session(true); next = micros(); continue; }
          draw = (p1 & kDrawBit) != 0;   // the host's: player 1
          snescore_set_pad(p1 & ~kDrawBit);
          snescore_set_pad2(p2 & ~kDrawBit);
        } else {
          snescore_set_pad(read_pad());
          snescore_set_pad2(0);
#ifdef LINK_TEST
          link_test::frame();
#endif
          // Every other frame is drawn (30fps); while running late, only after
          // kMaxSkip skipped ones. Only with an output frame free (the display
          // holds one, one may be waiting for it).
          int32_t late = (int32_t)(t0 - next);
          draw = skipped >= 1 && (late < (int32_t)kFrameUs || skipped >= kMaxSkip);
          draw = draw && snescore_render_idle();
        }
        snescore_skip_render(!draw);
        trace("run", run_index_);
        snescore_run_frame();
        if (in_session_) {
          mix_frame_2p();
          if (sframe_ % snes_link::kHashEvery == 0) snes_link::record_hash(sframe_, snescore_state_hash());
          snes_link::check_hash();
          sframe_++;
        }
        run_index_++;
        trace("ran", run_index_);
        skipped = snescore_frame_rendered() ? 0 : skipped + 1;
        uint32_t t1 = micros();

        // The newest drawn frame, once the display has sent the last one.
        if (!disp_busy_) {
          int h = 0;
          const uint16_t* frame = snescore_latest_frame(&h);
          if (frame) {
            disp_src_ = frame;
            disp_h_ = h;
            disp_busy_ = true;
            xTaskNotifyGive(disp_task_);
          }
        }
        uint32_t t2 = micros();

        next += kFrameUs;
        int32_t ahead = (int32_t)(next - t2);
        if (ahead > 0) {
          // sleep through most of it (the shell's loop task and other core-1
          // work run then), spin the rest
          if (ahead > 2000) vTaskDelay(pdMS_TO_TICKS((ahead - 1000) / 1000));
          while ((int32_t)(next - micros()) > 0) {}
          since_yield = 0;
        } else {
          if (ahead < -100000) next = t2;
          if (++since_yield >= 8) { vTaskDelay(1); since_yield = 0; }
        }
        uint32_t t3 = micros();
        perf_[0] += t1 - t0;   // emulation (and drawing)
        if (snescore_frame_rendered()) perf_drawn_us_ += t1 - t0;
        perf_[1] += t2 - t1;   // display hand-off
        perf_[2] += t3 - t2;   // waiting for the frame's slot
        perf_wait_ += tw;
        perf_rendered_ += snescore_frame_rendered();
        log_perf();
      }
    }

    uint32_t perf_[3]{};
    uint32_t perf_wait_{0};   // two-player: waiting for the other side's buttons
    uint32_t perf_rendered_{0};
    uint32_t perf_drawn_us_{0};

    uint32_t perf_start_us_{0};
    uint32_t perf_frames_{0};

    // Every 5s: frame rate and where the time went over that span.
    void log_perf() {
      uint32_t now = micros();
      if (perf_frames_++ == 0) { perf_start_us_ = now; return; }
      if (now - perf_start_us_ < 5000000) return;
      float n = perf_frames_ - 1;
      float ms = (now - perf_start_us_) / 1000.0f / n;
      uint32_t skipped = (uint32_t)n - perf_rendered_;
      snes_logf("[snes] %.1f fps (%.0f%% drawn): emu %.1f ms/frame (drawn %.1f, skipped %.1f), other %.1f, idle %.1f\n",
                    1000.0f / ms, 100.0f * perf_rendered_ / n, perf_[0] / 1000.0f / n,
                    perf_rendered_ ? perf_drawn_us_ / 1000.0f / perf_rendered_ : 0.0f,
                    skipped ? (perf_[0] - perf_drawn_us_) / 1000.0f / skipped : 0.0f,
                    perf_[1] / 1000.0f / n, perf_[2] / 1000.0f / n);
#ifdef LINK_TEST
      link_test::stats_log(snes_logf);
#endif
      if (in_session_) {
        snes_logf("[snes2p] waiting for the other side %.2f ms/frame\n", perf_wait_ / 1000.0f / n);
        snes_link::log_stats(snes_logf, (uint32_t)n);
      }
      perf_wait_ = 0;
#ifdef SNES_PROFILE
      {
        float mhz = getCpuFrequencyMhz() * 1000.0f;   // cycles per ms
        float render = s9x_prof_render / mhz, apu = s9x_prof_apu / mhz;
        s9x_prof_render = s9x_prof_apu = 0;
        snes_logf("[snes]   profile: render %.1f ms per drawn frame, spc700 %.1f ms/frame, cpu+rest %.1f ms/frame\n",
                  perf_rendered_ ? render / perf_rendered_ : 0.0f, apu / n, perf_[0] / 1000.0f / n - (render + apu) / n);
      }
#endif
#ifdef SNES_AUTOSTART
      if (disp_frames_) snes_logf("[snes]   display: %u frames shown, %.1f ms each, %d non-black pixels in one\n", (unsigned)disp_frames_, disp_us_ / 1000.0f / disp_frames_, disp_lit_);
#else
      if (disp_frames_) snes_logf("[snes]   display: %u frames shown, %.1f ms each\n", (unsigned)disp_frames_, disp_us_ / 1000.0f / disp_frames_);
#endif
#ifdef SNES_AUTOSTART
      snes_logf("[snes]   stack headroom: emu %u disp %u gfx %u save %u, internal free %u\n",
                    (unsigned)uxTaskGetStackHighWaterMark(emu_task_), (unsigned)uxTaskGetStackHighWaterMark(disp_task_),
                    (unsigned)uxTaskGetStackHighWaterMark(gfx_task_),
                    save_task_ ? (unsigned)uxTaskGetStackHighWaterMark(save_task_) : 0u,
                    heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
#endif
      disp_us_ = disp_frames_ = 0;
      memset(perf_, 0, sizeof(perf_));
      perf_rendered_ = 0;
      perf_drawn_us_ = 0;
      perf_frames_ = 0;
    }

    // Core-0 audio task: the core mixes straight into the engine's buffer
    // (22050Hz mono), whatever the emulation is doing on the other core.
    //
    // SNES games leave a lot of headroom (SMW plays around -32dBFS, DKC
    // -24dBFS) and sounded quieter than the NES and GB at the same volume,
    // so the mix is doubled; a peak limiter (instant attack, ~0.2s release)
    // keeps the loud ones (Chou Makai Mura already peaks at full scale)
    // from clipping.
    static constexpr float kGain = 2.0f;
    static constexpr float kLimit = 30000.0f;
    float lim_env_{0.0f};   // peak envelope of the amplified signal
    int16_t hold_{0};       // two-player: the last sample, for an empty ring

    static void audio_fill(void* ctx, int16_t* buf, int frames) {
      SnesScene* self = static_cast<SnesScene*>(ctx);
      if (!self->running_) { memset(buf, 0, frames * sizeof(int16_t)); return; }
      if (self->mix_on_emu_) {
        // two-player: mixed by the emulation (mix_frame_2p); short: hold the last sample
        size_t got = xStreamBufferReceive(self->ring_, buf, frames * sizeof(int16_t), 0) / sizeof(int16_t);
        int16_t hold = got ? buf[got - 1] : self->hold_;
        for (int i = (int)got; i < frames; i++) buf[i] = hold;
        self->hold_ = hold;
      } else {
        snescore_mix_mono(buf, frames);
      }
      const float release = 0.99977f;   // exp(-1 / (0.2s * 22050Hz))
      float env = self->lim_env_;
      for (int i = 0; i < frames; i++) {
        float v = buf[i] * kGain;
        float a = v < 0 ? -v : v;
        env = a > env ? a : env * release;
        if (env > kLimit) v *= kLimit / env;
        buf[i] = (int16_t)v;
      }
      self->lim_env_ = env;
    }

    /* ---- display (core 0) ---- */

    static void disp_trampoline(void* p) { static_cast<SnesScene*>(p)->disp_loop(); }

    // The LCD, while a game runs, is driven through ESP-IDF's spi_master
    // alone, with DMA, so core 0 isn't tied up for the ~25ms a frame takes
    // to send. Two things make that work on this board (src/lcdtest):
    //  - the panel's CS is tied low, so it frames bytes by counting clocks
    //    from reset; setting the bus up puts a stray edge on SCLK, so the
    //    panel is reset and re-initialized (TFT_eSPI's init) afterwards;
    //  - spi_master leaves SPI2's DMA_TX_ENA set, which stops TFT_eSPI's
    //    register-level writes from going out, so it is cleared before that
    //    init, and TFT_eSPI isn't used again (no volume overlay in games).
    spi_device_handle_t lcd_{nullptr};
    uint16_t* lcd_buf_[2]{nullptr, nullptr};
    uint8_t* lcd_cmd_{nullptr};

    // The LCD's DMA buffers (internal RAM, DMA-capable).
    bool lcd_alloc() {
      for (int i = 0; i < 2; i++) {
        lcd_buf_[i] = (uint16_t*)heap_caps_malloc(kLcdRows * kW * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!lcd_buf_[i]) return false;
      }
      lcd_cmd_ = (uint8_t*)heap_caps_malloc(16, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
      return lcd_cmd_ != nullptr;
    }

    bool lcd_init() {
      spi_bus_config_t bus = {};
      bus.mosi_io_num = TFT_MOSI;
      bus.miso_io_num = -1;
      bus.sclk_io_num = TFT_SCLK;
      bus.quadwp_io_num = -1;
      bus.quadhd_io_num = -1;
      bus.max_transfer_sz = kLcdRows * kW * 2;
      if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
      spi_device_interface_config_t dev = {};
      dev.clock_speed_hz = 40000000;
      dev.mode = 3;   // as TFT_eSPI for an ST7789 without CS
      dev.spics_io_num = -1;
      dev.queue_size = 2;
      dev.flags = SPI_DEVICE_NO_DUMMY | SPI_DEVICE_HALFDUPLEX;
      dev.pre_cb = snes_lcd_pre_cb;
      if (spi_bus_add_device(SPI2_HOST, &dev, &lcd_) != ESP_OK) return false;
      // re-sync the panel (see above)
      volatile uint32_t* dma_conf = (volatile uint32_t*)(DR_REG_SPI2_BASE + 0x30);
      *dma_conf &= ~((1u << 27) | (1u << 28));   // DMA_RX_ENA, DMA_TX_ENA
      TFT_eSPI& s = *screen_;
      s.init();
      s.setRotation(1);
      s.fillScreen(TFT_BLACK);
      screen_area::use(s);
      return true;
    }

    void lcd_send(const uint8_t* p, int n, int dc) {
      spi_transaction_t t = {};
      memcpy(lcd_cmd_, p, n);
      t.length = 8 * n;
      t.tx_buffer = lcd_cmd_;
      t.user = (void*)(intptr_t)dc;
      spi_device_polling_transmit(lcd_, &t);
    }

    // x in the screen area (board.h): the panel's columns from SCREEN_X0
    void lcd_window(int x0, int y0, int x1, int y1) {
      x0 += SCREEN_X0;
      x1 += SCREEN_X0;
      uint8_t caset = 0x2a, raset = 0x2b, ramwr = 0x2c;
      uint8_t c[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
      uint8_t r[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
      lcd_send(&caset, 1, 0); lcd_send(c, 4, 1);
      lcd_send(&raset, 1, 0); lcd_send(r, 4, 1);
      lcd_send(&ramwr, 1, 0);
    }

    void disp_loop() {
      bool ok = lcd_init();
      snes_logf("[snes] display %s, internal free %u\n", ok ? "on (DMA)" : "FAILED",
                    heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
      if (!ok) {
        // the bus didn't come up: say so on the panel the old way
        screen_->fillScreen(TFT_BLACK);
        screen_->setTextColor(TFT_RED, TFT_BLACK);
        screen_->setTextDatum(MC_DATUM);
        screen_->drawString("DISPLAY INIT FAILED", SCREEN_W / 2, SCREEN_H / 2, 2);
        vTaskDelete(nullptr);
      }
      uint32_t fps_t = micros(), fps_run = run_index_, fps_shown = shown_total_;
      for (;;) {
        // wake at least every 50ms for the volume bar and fps readout
        bool got = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50)) != 0;
        draw_volume();
        draw_battery();
        uint32_t now = micros();
#ifdef SNES_SHOW_FPS
        if (now - fps_t >= 1000000) {
          float sec = (now - fps_t) / 1e6f;
          draw_fps((int)((run_index_ - fps_run) / sec + 0.5f), (int)((shown_total_ - fps_shown) / sec + 0.5f));
          fps_t = now, fps_run = run_index_, fps_shown = shown_total_;
        }
#else
        (void)now, (void)fps_t, (void)fps_run, (void)fps_shown;
#endif
        if (!got) continue;
        uint32_t t0 = micros();
#ifndef SNES_NO_DISPLAY
        push_frame(disp_src_, disp_h_);
#endif
        shown_total_++;
#ifdef SNES_AUTOSTART
        if (disp_frames_ == 0) {   // once per log period: is the frame black?
          int lit = 0;
          for (int i = 0; i < disp_h_ * kW; i++) lit += disp_src_[i] != 0;
          disp_lit_ = lit;
        }
#endif
        disp_us_ += micros() - t0;
        disp_frames_++;
        disp_busy_ = false;
      }
    }

    // Frame rate readout in the left border (outside the 256-wide picture,
    // so it costs the emulation nothing), with SNES_SHOW_FPS only
    // (env:v2-snes-fps): the case covers most of that border, and the
    // narrower one left overlaps it. Emulated fps in white above,
    // shown fps in grey below, 3x5 digits drawn 3x. Sent once a second, only
    // when a number changed (~1.5KB).
    static constexpr int kFpsScale = 3, kFpsX = 5, kFpsY = 4;
    static constexpr int kFpsW = 2 * 3 * kFpsScale + kFpsScale;   // two digits and a gap: 21
    static constexpr int kFpsLineH = 5 * kFpsScale + 5;           // 20
    static constexpr int kFpsH = kFpsLineH + 5 * kFpsScale;       // 35

    void draw_fps(int emu, int shown) {
      if (emu > 99) emu = 99;
      if (shown > 99) shown = 99;
      if (emu == fps_drawn_[0] && shown == fps_drawn_[1]) return;
      fps_drawn_[0] = emu, fps_drawn_[1] = shown;
      // 3x5 digits, a row per 3 bits (MSB = left)
      static const uint8_t font[10][5] = {
        {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
        {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
      };
      uint16_t* buf = lcd_buf_[0];   // free between frames (this task's)
      memset(buf, 0, kFpsW * kFpsH * 2);
      const int vals[2] = {emu, shown};
      const uint16_t colors[2] = {0xFFFF, 0x8410};   // white, grey (RGB565)
      for (int line = 0; line < 2; line++) {
        uint16_t c = (uint16_t)((colors[line] << 8) | (colors[line] >> 8));   // panel byte order
        int digits[2] = {vals[line] / 10, vals[line] % 10};
        for (int d = 0; d < 2; d++) {
          if (d == 0 && digits[0] == 0) continue;   // no leading zero
          for (int r = 0; r < 5; r++) {
            for (int col = 0; col < 3; col++) {
              if (!(font[digits[d]][r] & (4 >> col))) continue;
              for (int dy = 0; dy < kFpsScale; dy++) {
                int y = line * kFpsLineH + r * kFpsScale + dy;
                int x = d * (3 * kFpsScale + kFpsScale) + col * kFpsScale;
                for (int dx = 0; dx < kFpsScale; dx++) buf[y * kFpsW + x + dx] = c;
              }
            }
          }
        }
      }
      lcd_window(kFpsX, kFpsY, kFpsX + kFpsW - 1, kFpsY + kFpsH - 1);
      spi_transaction_t t = {};
      t.length = kFpsW * kFpsH * 16;
      t.tx_buffer = buf;
      t.user = (void*)1;
      spi_device_polling_transmit(lcd_, &t);
    }

    // Volume bar in the left border, below the fps readout: shown for 1.2s
    // after the volume changes (as the shell's overlay elsewhere, which
    // can't draw here: the LCD is on spi_master while a game runs). Filled
    // from the bottom.
    // the games' place (battery_badge.h); 9x160x2 fits a DMA buffer
    static constexpr int kVolX = kGameVolumeX, kVolY = kGameVolumeY, kVolW = kGameVolumeW, kVolH = kGameVolumeH;
    uint32_t vol_seq_{0}, vol_until_{0};
    int vol_drawn_{-1};   // level shown, -1: hidden

    void draw_volume() {
      uint32_t seq = audio_->volume_generation();
      if (seq != vol_seq_) { vol_seq_ = seq; vol_until_ = millis() + 1200; }
      bool visible = (int32_t)(millis() - vol_until_) < 0;
      int level = visible ? audio_->current_volume() : -1;
      if (level == vol_drawn_) return;
      vol_drawn_ = level;
      auto be = [](uint16_t c) { return (uint16_t)((c << 8) | (c >> 8)); };   // panel byte order
      uint16_t* buf = lcd_buf_[0];   // free between frames (this task's)
      if (level < 0) {
        memset(buf, 0, kVolW * kVolH * 2);
      } else {
        int max = audio_->max_volume();
        int filled = max > 0 ? (kVolH - 4) * level / max : 0;
        for (int y = 0; y < kVolH; y++) {
          for (int x = 0; x < kVolW; x++) {
            uint16_t c;
            if (x == 0 || y == 0 || x == kVolW - 1 || y == kVolH - 1) c = TFT_LIGHTGREY;
            else if (x >= 2 && x < kVolW - 2 && y >= kVolH - 2 - filled && y < kVolH - 2) c = TFT_BLUE;
            else c = TFT_DARKGREY;
            buf[y * kVolW + x] = be(c);
          }
        }
      }
      lcd_window(kVolX, kVolY, kVolX + kVolW - 1, kVolY + kVolH - 1);
      spi_transaction_t t = {};
      t.length = kVolW * kVolH * 16;
      t.tx_buffer = buf;
      t.user = (void*)1;
      spi_device_polling_transmit(lcd_, &t);
    }

    // The battery badge right of the picture, as the other games show it
    // (battery_badge.h): drawn into its sprite (memory only), sent here.
    BatteryBadge battery_{BatteryBadge::Layout::Column};

    void draw_battery() {
      if (!battery_.update(*screen_, power_->status())) return;
      const uint16_t* px = battery_.pixels();   // big-endian already; PSRAM, so copied for DMA
      int w = battery_.width(), h = battery_.height();
      memcpy(lcd_buf_[0], px, w * h * 2);
      lcd_window(kGameBatteryX, kGameBatteryY, kGameBatteryX + w - 1, kGameBatteryY + h - 1);
      spi_transaction_t t = {};
      t.length = w * h * 16;
      t.tx_buffer = lcd_buf_[0];
      t.user = (void*)1;
      spi_device_polling_transmit(lcd_, &t);
    }

    // RGB565 rows (native byte order) to the panel (big-endian) through two
    // small DMA buffers: one is filled while the other is sent.
    void push_frame(const uint16_t* src, int h) {
      int y0 = (SCREEN_H - h) / 2;
      if (h != shown_h_) {   // 224 <-> 239 lines: clear the bands
        clear_panel();
        shown_h_ = h;
        fps_drawn_[0] = fps_drawn_[1] = -1;   // the readout went with them
        if (vol_drawn_ >= 0) vol_drawn_ = -2;  // and the volume bar (redrawn if still shown)
        battery_.invalidate();                 // and the battery badge
      }
      lcd_window(kOffX, y0, kOffX + kW - 1, y0 + h - 1);
      spi_transaction_t t[2] = {};
      int queued = 0, b = 0;
      for (int y = 0; y < h; y += kLcdRows) {
        int rows = h - y < kLcdRows ? h - y : kLcdRows;
        if (queued == 2) {   // buffer b's previous transfer must be done
          spi_transaction_t* done;
          spi_device_get_trans_result(lcd_, &done, portMAX_DELAY);
          queued--;
        }
        const uint16_t* in = src + y * kW;
        uint16_t* out = lcd_buf_[b];
        for (int i = 0; i < rows * kW; i++) {
          uint16_t v = in[i];
          out[i] = (uint16_t)((v << 8) | (v >> 8));
        }
        t[b] = spi_transaction_t{};
        t[b].length = rows * kW * 16;
        t[b].tx_buffer = out;
        t[b].user = (void*)1;
        spi_device_queue_trans(lcd_, &t[b], portMAX_DELAY);
        queued++;
        b ^= 1;
      }
      while (queued--) {
        spi_transaction_t* done;
        spi_device_get_trans_result(lcd_, &done, portMAX_DELAY);
      }
    }

    void clear_panel() {
      memset(lcd_buf_[0], 0, kLcdRows * kW * 2);
      lcd_window(0, 0, SCREEN_W - 1, SCREEN_H - 1);
      for (int pixels = SCREEN_W * SCREEN_H; pixels > 0; pixels -= kLcdRows * kW) {
        spi_transaction_t t = {};
        t.length = (pixels < kLcdRows * kW ? pixels : kLcdRows * kW) * 16;
        t.tx_buffer = lcd_buf_[0];
        t.user = (void*)1;
        spi_device_polling_transmit(lcd_, &t);
      }
    }
};

}  // namespace snes
}  // namespace yomogame
