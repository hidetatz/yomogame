#pragma once

#include <Arduino.h>
#include <SD.h>
#include <LittleFS.h>
#include <FS.h>
#include <stdlib.h>
#include <strings.h>
#include <esp_heap_caps.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/stream_buffer.h>

#include <TFT_eSPI.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <soc/soc.h>

#include <audio.h>
#include <input.h>
#include <volume_overlay.h>

#include "../scene.h"
#include "../nes/hw_config.h"
#include "snescore.h"

// --- core allocation hooks (src/snes/snes_alloc.h), single TU via yomogame.h ---
//
// The emulation's hottest memory, WRAM (in the 128KB+ Snes struct) and ARAM
// (64KB), has to be in internal RAM, and together they only just fit the
// largest free internal block, if nothing small lands there first. So
// allocations of 64KB and up are carved from an arena that takes that block,
// and once those two are out the rest of the block goes back to the heap for
// the smaller allocations (renderer scratch, DSP, ...). VRAM lives in PSRAM
// (src/snes/ppu.c). Whatever doesn't fit falls back to PSRAM (slower, still
// correct). Nothing is freed: the SNES scene runs until reset.
namespace yomogame {
namespace snes {
inline uint8_t* g_arena_base = nullptr;
inline uint8_t* g_arena = nullptr;
inline size_t g_arena_left = 0;
}  // namespace snes
}  // namespace yomogame

extern "C" void* snes_alloc_fast(size_t n) {
  using namespace yomogame::snes;
  n = (n + 15) & ~(size_t)15;
  if (n >= 65536 && n <= g_arena_left) {
    void* p = g_arena;
    g_arena += n;
    g_arena_left -= n;
    // After WRAM and ARAM, what is left can't hold another such buffer:
    // give it back to the heap for the smaller allocations that follow.
    if (g_arena_left < 65536) {
      heap_caps_realloc(g_arena_base, g_arena - g_arena_base, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      g_arena_left = 0;
    }
    return p;
  }
  if (n < 65536) {
    if (void* p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) return p;
  }
  Serial.printf("[snes] %u bytes fell back to PSRAM\n", (unsigned)n);
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void* snes_alloc_slow(size_t n) {
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void* snes_realloc_slow(void* p, size_t n) {
  return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

namespace yomogame {
namespace snes {

// spi_master pre-transfer callback (ISR) for the LCD: D/C from t->user,
// 0 = command, 1 = data. (A plain static function: IRAM_ATTR on an inline
// class member trips the linker's literal placement.)
static void IRAM_ATTR snes_lcd_pre_cb(spi_transaction_t* t) {
  gpio_set_level((gpio_num_t)TFT_DC, (int)(intptr_t)t->user);
}

// Pick a .sfc/.smc ROM from SD /snes/, then run the SNES core (src/snes):
// emulation on a core-1 task, PPU lines rendered by a worker on core 0
// (snescore_async_*), frames shown one frame late (snescore_prev_frame_ref)
// by a core-0 display task that sends them to the LCD with DMA.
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

      TFT_eSPI& s = ctx.screen;
      s.fillScreen(TFT_BLACK);
      s.setTextColor(TFT_WHITE, TFT_BLACK);
      s.setTextDatum(MC_DATUM);

      if (SCREEN_W < kW) {
        s.drawString("SNES NEEDS A 320x240 SCREEN", SCREEN_W / 2, SCREEN_H / 2, 1);
        state_ = State::DEAD;
        return;
      }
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
      selected_ = 0;
      dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::PICK;
#ifdef SNES_AUTOSTART
      // development: start the named ROM straight away (env:v2-snes-dev)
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

  private:
    enum class State { PICK, ERROR, RUN, DEAD };

    static constexpr int kW = SNESCORE_W;               // 256
    static constexpr int kOffX = (SCREEN_W - kW) / 2;    // 32 on V2
    static constexpr int kMaxRoms = 24;
    static constexpr int kNameMax = 256;                 // FAT long names fit whole
    static constexpr int kRows = 6;
    static constexpr int kLcdRows = 2;                   // LCD DMA chunk: 2 lines (1KB), internal RAM is scarce
    static constexpr int kSnesSamples = 534;             // per frame at 32040Hz (as tools/snes)
    static constexpr int kOutRate = 22050;               // audio engine rate (mono)
    static constexpr int kNominalOut = kSnesSamples * kOutRate / 32040;   // 367
    static constexpr int kMaxOut = kOutRate / 10;        // 100ms per frame at most
    static constexpr size_t kRingBytes = 8192;           // ~185ms of audio
    static constexpr size_t kPaceBytes = 4096;           // above this, run at real speed

    State state_{State::DEAD};
    TFT_eSPI* screen_{nullptr};
    volui::VolumeOverlay* overlay_{nullptr};
    input::Buttons* buttons_{nullptr};

    char roms_[kMaxRoms][kNameMax];
    int rom_count_{0};
    int selected_{0};
    bool dirty_{true};
    input::ButtonState prev_{};
    char rom_path_[kNameMax + 8]{};
    char srm_path_[kNameMax + 8]{};

    // emulation task (core 1)
    TaskHandle_t emu_task_{nullptr};
    uint32_t run_index_{0};
    uint32_t last_frame_us_{0};
    bool select_alone_{false};
    int select_tap_frames_{0};
    uint32_t sram_seen_{0}, sram_saved_{0};

    // display task (core 0): one frame at a time, handed over by the emulation
    TaskHandle_t disp_task_{nullptr};
    TaskHandle_t ppu_task_{nullptr};
    const uint16_t* disp_src_{nullptr};
    int disp_h_{0};
    volatile bool disp_busy_{false};
    volatile uint32_t disp_us_{0}, disp_frames_{0};   // for log_perf
    volatile int disp_lit_{0};
    int shown_h_{0};

    // audio (buffers in PSRAM: internal RAM is all the emulation's)
    StreamBufferHandle_t audio_ring_{nullptr};
    StaticStreamBuffer_t audio_ring_ctl_;
    uint8_t* audio_ring_mem_{nullptr};
    int16_t* audio_stereo_{nullptr};
    int16_t* audio_mono_{nullptr};
    int16_t last_sample_{0};

    /* ---- ROM list ---- */

    void scan_roms() {
      rom_count_ = 0;
      File root = SD.open("/snes");
      if (!root) return;
      for (File f = root.openNextFile(); f && rom_count_ < kMaxRoms; f = root.openNextFile()) {
        if (!f.isDirectory()) {
          const char* n = f.name();
          size_t len = strlen(n);
          if (len > 4 && (strcasecmp(n + len - 4, ".sfc") == 0 || strcasecmp(n + len - 4, ".smc") == 0)) {
            strncpy(roms_[rom_count_], n, kNameMax - 1);
            roms_[rom_count_][kNameMax - 1] = '\0';
            rom_count_++;
          }
        }
        f.close();
      }
      root.close();
      if (rom_count_ > 1) {
        qsort(roms_, rom_count_, sizeof(roms_[0]), [](const void* a, const void* b) {
          return strcasecmp((const char*)a, (const char*)b);
        });
      }
    }

    Scene* tick_pick(Context& ctx) {
      if (dirty_) { draw_pick(ctx.screen); dirty_ = false; }
      input::ButtonState b = ctx.buttons.get();
      if (b.A && !prev_.A) {
        prev_ = b;
        start(ctx);
        return nullptr;
      }
      if (b.B && !prev_.B) return make_select_scene();
      int prev_selected = selected_, prev_top = list_top();
      if (b.DOWN && !prev_.DOWN && selected_ < rom_count_ - 1) selected_++;
      if (b.UP   && !prev_.UP   && selected_ > 0)              selected_--;
      if (selected_ != prev_selected) {
        if (list_top() != prev_top) {
          draw_rows(ctx.screen);
        } else {
          draw_row(ctx.screen, prev_selected);
          draw_row(ctx.screen, selected_);
        }
      }
      prev_ = b;
      return nullptr;
    }

    void draw_pick(TFT_eSPI& s) {
      s.fillScreen(TFT_BLACK);
      s.setTextDatum(TC_DATUM);
      s.setTextColor(TFT_GOLD, TFT_BLACK);
      s.drawString("SELECT ROM", SCREEN_W / 2, 10, 2);
      draw_rows(s);
      s.setTextDatum(TC_DATUM);
      s.setTextColor(TFT_GOLD, TFT_BLACK);
      s.drawString("A: play   B: back", SCREEN_W / 2, 210, 2);
    }

    int list_top() const { return selected_ < kRows ? 0 : selected_ - (kRows - 1); }

    void draw_rows(TFT_eSPI& s) {
      for (int i = 0; i < kRows && list_top() + i < rom_count_; i++) draw_row(s, list_top() + i);
    }

    static void fit_name(TFT_eSPI& s, const char* name, int max_w, char* out, size_t out_size) {
      strncpy(out, name, out_size - 1);
      out[out_size - 1] = '\0';
      if (s.textWidth(out, 1) <= max_w) return;
      int dots = s.textWidth("...", 1);
      for (size_t len = strlen(out); len > 0 && s.textWidth(out, 1) + dots > max_w; ) out[--len] = '\0';
      strncat(out, "...", out_size - strlen(out) - 1);
    }

    void draw_row(TFT_eSPI& s, int idx) {
      const int bar_h = 18;
      int y = 45 + (idx - list_top()) * 28;
      bool sel = idx == selected_;
      s.setTextDatum(ML_DATUM);
      s.fillRect(6, y - bar_h / 2, SCREEN_W - 12, bar_h, sel ? TFT_MAROON : TFT_BLACK);
      s.setTextColor(TFT_WHITE, sel ? TFT_MAROON : TFT_BLACK);
      char shown[kNameMax];
      fit_name(s, roms_[idx], SCREEN_W - 24, shown, sizeof(shown));
      s.drawString(shown, 12, y, 1);
    }

    void show_error(TFT_eSPI& s, const char* msg) {
      s.fillScreen(TFT_BLACK);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(TFT_RED, TFT_BLACK);
      s.drawString(msg, SCREEN_W / 2, SCREEN_H / 2 - 10, 2);
      s.setTextColor(TFT_GOLD, TFT_BLACK);
      s.drawString("B: back", SCREEN_W / 2, 210, 2);
      state_ = State::ERROR;
    }

    void tick_error(Context& ctx) {
      input::ButtonState b = ctx.buttons.get();
      if (b.B && !prev_.B) { dirty_ = true; state_ = State::PICK; }
      prev_ = b;
    }

    /* ---- start ---- */

    static void log_heap(const char* when) {
      Serial.printf("[snes] %s: internal free %u (largest %u), psram free %u\n", when,
                    heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                    heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                    heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#ifdef SNES_AUTOSTART
      heap_caps_print_heap_info(MALLOC_CAP_INTERNAL);
#endif
    }

    // development builds: trace the first few frames
    static void trace(const char* what, uint32_t n) {
#ifdef SNES_AUTOSTART
      if (n < 3) Serial.printf("[snes] %s %u\n", what, (unsigned)n);
#endif
    }

    void start(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      snprintf(rom_path_, sizeof(rom_path_), "/snes/%s", roms_[selected_]);
      snprintf(srm_path_, sizeof(srm_path_), "/snes/%s", roms_[selected_]);
      strcpy(srm_path_ + strlen(srm_path_) - 4, ".srm");

      s.fillScreen(TFT_BLACK);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(TFT_WHITE, TFT_BLACK);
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

      LittleFS.end();   // mounted for the boot chime; this scene never returns
      if (!lcd_alloc()) { show_error(s, "NO DISPLAY MEMORY"); return; }
      log_heap("before core");
      g_arena_left = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      g_arena_left = g_arena_left > 64 ? g_arena_left - 64 : 0;
      g_arena = g_arena_base = (uint8_t*)heap_caps_malloc(g_arena_left, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (!g_arena) g_arena_left = 0;
      if (!snescore_init()) { show_error(s, "OUT OF MEMORY"); return; }
      if (g_arena_left) {   // fewer than two big buffers taken: return the rest anyway
        heap_caps_realloc(g_arena_base, g_arena - g_arena_base ? g_arena - g_arena_base : 16, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        g_arena_left = 0;
      }
      if (!snescore_load_owned(rom, (int)len)) { show_error(s, "UNSUPPORTED ROM"); return; }
      load_sram();
      void* worker = snescore_async_enable();
      log_heap("after core");

      audio_ring_mem_ = (uint8_t*)heap_caps_malloc(kRingBytes + 1, MALLOC_CAP_SPIRAM);
      audio_stereo_ = (int16_t*)heap_caps_malloc(kSnesSamples * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
      audio_mono_ = (int16_t*)heap_caps_malloc(kMaxOut * sizeof(int16_t), MALLOC_CAP_SPIRAM);
      if (!audio_ring_mem_ || !audio_stereo_ || !audio_mono_) { show_error(s, "OUT OF MEMORY"); return; }
      audio_ring_ = xStreamBufferCreateStatic(kRingBytes, 1, audio_ring_mem_, &audio_ring_ctl_);

      s.fillScreen(TFT_BLACK);
      state_ = State::RUN;
      ctx.audio.set_source(&SnesScene::audio_fill, this);

      // Core 0: the render worker spins waiting for lines (so that core's
      // idle-task watchdog goes off); at priority 1 everything else there
      // (audio, display, system) preempts it.
      disableCore0WDT();
      bool ok =
        // stacks measured (stack headroom in the dev build's log) plus margin;
        // the emulation task also writes .srm saves to SD
        xTaskCreatePinnedToCore([](void* h) { snescore_async_worker(h); }, "snesppu", 2048, worker, 1, &ppu_task_, 0) == pdPASS &&
        xTaskCreatePinnedToCore(&SnesScene::disp_trampoline, "snesdisp", 2560, this, 3, &disp_task_, 0) == pdPASS &&
        xTaskCreatePinnedToCore(&SnesScene::emu_trampoline, "snes", 4608, this, 2, &emu_task_, 1) == pdPASS;
      log_heap("running");
      if (!ok) { Serial.println("[snes] task creation failed"); show_error(s, "OUT OF MEMORY"); return; }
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

    // Once a second: write the SRAM out once it has changed and then stayed
    // the same for a second (games write it in bursts).
    void poll_sram() {
      if (run_index_ % 60 != 0) return;
      int size;
      uint8_t* ram = snescore_sram(&size);
      if (!ram) return;
      uint32_t c = crc32(ram, size);
#ifdef SNES_AUTOSTART
      // development: exercise the save path once (writes what was loaded)
      if (run_index_ == 300) sram_saved_ = ~c, sram_seen_ = c;
#endif
      if (c != sram_saved_ && c == sram_seen_) {
        File f = SD.open(srm_path_, FILE_WRITE);
        bool ok = f && f.write(ram, size) == (size_t)size;
        if (f) f.close();
        if (ok) sram_saved_ = c;
        Serial.printf("[snes] save %s (%d bytes): %s\n", srm_path_, size, ok ? "ok" : "FAILED");
      }
      sram_seen_ = c;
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
      return pad;
    }
    bool select_held_{false};

    void emu_loop() {
      last_frame_us_ = micros();
      for (;;) {
        uint32_t t0 = micros();
        snescore_set_pad(read_pad());

        // No waiting for the display: the frame run now may draw into the
        // field it is still sending (two frames old), but the LCD transfer
        // (~0.12ms/line) runs ahead of line rendering (~0.2ms/line), so it
        // reads each line before it is redrawn; at worst a frame would show
        // a few newer lines at the bottom. The emulation itself never
        // depends on the display.
        uint32_t t1 = micros();
        trace("run", run_index_);
        snescore_run_frame();
        run_index_++;
        trace("ran", run_index_);
        uint32_t t2 = micros();

        int h = 0;
        const uint16_t* frame = snescore_prev_frame_ref(&h);
        if (frame && !disp_busy_) {
          disp_src_ = frame;
          disp_h_ = h;
          disp_busy_ = true;
          xTaskNotifyGive(disp_task_);
        }
        uint32_t t3 = micros();

        push_audio();
        uint32_t t4 = micros();
        poll_sram();
        vTaskDelay(1);   // the shell's loop task and other core-1 work
        uint32_t t5 = micros();
        perf_[0] += t1 - t0;   // input
        perf_[1] += t2 - t1;   // emulation
        perf_[2] += t3 - t2;   // waiting for the render core (previous frame)
        perf_[3] += t4 - t3;   // audio
        perf_[4] += t5 - t4;   // SRAM + yield
        log_perf();
      }
    }

    uint32_t perf_[5]{};

    uint32_t perf_start_us_{0};
    uint32_t perf_frames_{0};

    // Every 5s: average frame time over that span.
    void log_perf() {
      uint32_t now = micros();
      if (perf_frames_++ == 0) { perf_start_us_ = now; return; }
      if (now - perf_start_us_ < 5000000) return;
      float n = perf_frames_ - 1;
      float ms = (now - perf_start_us_) / 1000.0f / n;
      Serial.printf("[snes] %.1f ms/frame (%.1f fps): input %.1f emu %.1f render-wait %.1f audio %.1f other %.1f\n",
                    ms, 1000.0f / ms, perf_[0] / 1000.0f / n, perf_[1] / 1000.0f / n, perf_[2] / 1000.0f / n,
                    perf_[3] / 1000.0f / n, perf_[4] / 1000.0f / n);
#ifdef SNES_AUTOSTART
      if (disp_frames_) Serial.printf("[snes]   display: %u frames shown, %.1f ms each, %d non-black pixels in one\n", (unsigned)disp_frames_, disp_us_ / 1000.0f / disp_frames_, disp_lit_);
#else
      if (disp_frames_) Serial.printf("[snes]   display: %u frames shown, %.1f ms each\n", (unsigned)disp_frames_, disp_us_ / 1000.0f / disp_frames_);
#endif
#ifdef SNES_AUTOSTART
      Serial.printf("[snes]   stack headroom: emu %u disp %u ppu %u, internal free %u\n",
                    (unsigned)uxTaskGetStackHighWaterMark(emu_task_), (unsigned)uxTaskGetStackHighWaterMark(disp_task_),
                    (unsigned)uxTaskGetStackHighWaterMark(ppu_task_), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
#endif
      disp_us_ = disp_frames_ = 0;
      memset(perf_, 0, sizeof(perf_));
      perf_frames_ = 0;
    }

    // The frame's 534 stereo samples at 32040Hz, as mono at 22050Hz. While
    // the emulation keeps up, that is 367 samples and the blocking send
    // paces it to real time; when it is slower, each frame's audio is
    // stretched over the time the frame really took (slow motion), so the
    // sound doesn't break up.
    void push_audio() {
      int16_t* stereo = audio_stereo_;
      int16_t* mono = audio_mono_;
      snescore_samples(stereo, kSnesSamples);
      uint32_t now = micros();
      uint32_t dt = now - last_frame_us_;
      last_frame_us_ = now;
      int n = kNominalOut;
      if (xStreamBufferBytesAvailable(audio_ring_) < kPaceBytes) {
        n = (int)((uint64_t)dt * kOutRate / 1000000);
        if (n < kNominalOut) n = kNominalOut;
        if (n > kMaxOut) n = kMaxOut;
      }
      // linear interpolation over the frame, 16.16 fixed point
      uint32_t step = ((uint32_t)(kSnesSamples - 1) << 16) / (uint32_t)(n - 1);
      for (int i = 0; i < n; i++) {
        uint32_t pos = i * step;
        int j = pos >> 16, fr = pos & 0xffff;
        int a = (stereo[2 * j] + stereo[2 * j + 1]) / 2;
        int b = j + 1 < kSnesSamples ? (stereo[2 * j + 2] + stereo[2 * j + 3]) / 2 : a;
        mono[i] = (int16_t)(a + (((b - a) * fr) >> 16));
      }
      xStreamBufferSend(audio_ring_, mono, n * sizeof(int16_t), pdMS_TO_TICKS(100));
    }

    // Core-0 audio task: drain the ring; on underrun hold the last sample.
    static void audio_fill(void* ctx, int16_t* buf, int frames) {
      SnesScene* self = static_cast<SnesScene*>(ctx);
      size_t got = self->audio_ring_ ? xStreamBufferReceive(self->audio_ring_, buf, frames * sizeof(int16_t), 0) : 0;
      int n = got / sizeof(int16_t);
      int16_t hold = n > 0 ? buf[n - 1] : self->last_sample_;
      for (int i = n; i < frames; i++) buf[i] = hold;
      self->last_sample_ = buf[frames - 1];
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

    // The LCD's DMA buffers, taken before the emulation's memory (afterwards
    // internal RAM can be too short for them, depending on the game).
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
      Serial.printf("[snes] display %s, internal free %u\n", ok ? "on (DMA)" : "FAILED",
                    heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
      if (!ok) {
        // the bus didn't come up: say so on the panel the old way
        screen_->fillScreen(TFT_BLACK);
        screen_->setTextColor(TFT_RED, TFT_BLACK);
        screen_->setTextDatum(MC_DATUM);
        screen_->drawString("DISPLAY INIT FAILED", SCREEN_W / 2, SCREEN_H / 2, 2);
        vTaskDelete(nullptr);
      }
      for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t t0 = micros();
#ifndef SNES_NO_DISPLAY
        push_frame(disp_src_, disp_h_);
#endif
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

    // RGB565 rows (native byte order) to the panel (big-endian) through two
    // small DMA buffers: one is filled while the other is sent.
    void push_frame(const uint16_t* src, int h) {
      int y0 = (SCREEN_H - h) / 2;
      if (h != shown_h_) {   // 224 <-> 239 lines: clear the bands
        clear_panel();
        shown_h_ = h;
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
