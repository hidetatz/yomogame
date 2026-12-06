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
#include "../battery_badge.h"
#include "../menu_ui.h"
#include "../tetris/tetris_sound.h"
#include "../nes/hw_config.h"
#include "snescore.h"
#include "../link_test.h"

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
#if defined(LINK_TEST) && defined(LINK_RESERVE_KB)
static constexpr size_t kSnesReserve = LINK_RESERVE_KB * 1024;   // Wi-Fi's working memory
#else
static constexpr size_t kSnesReserve = 6 * 1024;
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
      log_heap("after core");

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

    // The scene's tasks, made from memory taken up front (task_mem_alloc):
    // the render helper, display, emulation and save tasks. Stack sizes
    // (bytes) are the dev build's measured use plus margin; the save task
    // writes .srm saves to SD.
    static constexpr uint32_t kStack[4] = {3072, 2560, 3584, 4096};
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
        uint32_t t0 = micros();
        snescore_set_pad(read_pad());
#ifdef LINK_TEST
        link_test::frame();
#endif

        // Every other frame is drawn (30fps); while running late, only after
        // kMaxSkip skipped ones. Only with an output frame free (the display
        // holds one, one may be waiting for it).
        int32_t late = (int32_t)(t0 - next);
        bool draw = skipped >= 1 && (late < (int32_t)kFrameUs || skipped >= kMaxSkip);
        draw = draw && snescore_render_idle();
        snescore_skip_render(!draw);
        trace("run", run_index_);
        snescore_run_frame();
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
        perf_rendered_ += snescore_frame_rendered();
        log_perf();
      }
    }

    uint32_t perf_[3]{};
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

    static void audio_fill(void* ctx, int16_t* buf, int frames) {
      SnesScene* self = static_cast<SnesScene*>(ctx);
      if (!self->running_) { memset(buf, 0, frames * sizeof(int16_t)); return; }
      snescore_mix_mono(buf, frames);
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

    void lcd_window(int x0, int y0, int x1, int y1) {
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
        if (now - fps_t >= 1000000) {
          float sec = (now - fps_t) / 1e6f;
          draw_fps((int)((run_index_ - fps_run) / sec + 0.5f), (int)((shown_total_ - fps_shown) / sec + 0.5f));
          fps_t = now, fps_run = run_index_, fps_shown = shown_total_;
        }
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
    // so it costs the emulation nothing): emulated fps in white above,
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
    static constexpr int kVolX = 10, kVolY = 60, kVolW = 12, kVolH = 170;   // 12x170x2 fits a DMA buffer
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
    BatteryBadge battery_{BatteryBadge::Layout::Stacked};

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
