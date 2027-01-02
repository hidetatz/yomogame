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

#include "hw_config.h"
#include "../scene.h"
#include "../menu_ui.h"
#include "../frame_pusher.h"

extern "C" {
#define PEANUT_GB_HEADER_ONLY 1
#include "gb_config.h"
#include "peanut_gb.h"
#include "minigb_apu.h"
#ifdef GB_LINK
#include "gb_link.h"
#endif
void gb_bind_apu(struct minigb_apu_ctx* apu);
}

namespace yomogame {
namespace gb {

class GbScene;
static GbScene* g_active_gb = nullptr;

// Pick a .gb/.gbc ROM from SD, then run Peanut-GB on a core-1 task.
// Carts with the CGB flag set (0x80 GBC-enhanced, 0xC0 GBC-only) run in
// Game Boy Color mode with their own palettes; plain DMG carts run in the
// fixed DMG-green palette below.
class GbScene : public Scene {
  public:
    void enter(Context& ctx) override {
      g_active_gb = this;
      screen_  = &ctx.screen;
      overlay_ = &ctx.game_overlay;
      buttons_ = &ctx.buttons;
      audio_   = &ctx.audio;

      ctx.screen.fillScreen(TFT_BLACK);
      ctx.screen.setTextColor(TFT_WHITE, TFT_BLACK);
      ctx.screen.setTextDatum(MC_DATUM);

      if (!SD.begin(SD_CS, sd_spi_bus(), 10000000)) {
        ctx.screen.drawString(sd_mount_error(), SCREEN_W / 2, SCREEN_H / 2, 1);
        state_ = State::DEAD;
        return;
      }
      scan_roms();
      if (rom_count_ == 0) {
        ctx.screen.drawString("NO .gb ON SD", SCREEN_W / 2, SCREEN_H / 2, 1);
        state_ = State::DEAD;
        return;
      }
      ui::MenuSound::get().attach(ctx.audio);   // the cursor sound while the list shows
      list_.begin(ctx.screen, ui::Sys::Gb, roms_[0], sizeof(roms_[0]), rom_count_, saves_);
      selected_ = 0;
      dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::PICK;
#ifdef GB_AUTOSTART
      // development: start the named ROM straight away (env:v2-gb-link-dev with GB_ROM set)
      for (int i = 0; i < rom_count_; i++) Serial.printf("[gb] rom: %s\n", roms_[i]);
      for (int i = 0; i < rom_count_; i++)
        if (strcmp(roms_[i], GB_AUTOSTART) == 0) { selected_ = i; start_emu(ctx); break; }
#endif
    }

    Scene* tick(Context& ctx) override {
      if (state_ == State::PICK) { if (Scene* s = tick_pick(ctx)) return s; }
      return this;
    }

    void exit(Context& ctx) override {
#ifdef GB_LINK
      link::end_radio();
#endif
      ctx.audio.set_source(nullptr, nullptr);
      g_active_gb = nullptr;
    }

    bool owns_overlay() override { return state_ == State::RUN; }
    uint16_t overlay_bg() override { return state_ == State::RUN ? TFT_BLACK : list_.background(); }

  private:
    static constexpr int GBW = LCD_WIDTH;              // 160
    static constexpr int GBH = LCD_HEIGHT;             // 144
    static constexpr int OUTW = GBW * 3 / 2;           // 240 (1.5x, aspect-correct)
    static constexpr int OUTH = GBH * 3 / 2;           // 216
    static constexpr int OFFX = (SCREEN_W - OUTW) / 2; // 40
    static constexpr int OFFY = (SCREEN_H - OUTH) / 2; // 12
    static constexpr int kMaxRoms = 24;
    // FAT long names are at most 255 chars, so every name fits whole (a
    // truncated name would open the wrong file).
    static constexpr int kNameMax = 256;
    static constexpr int kMono = AUDIO_SAMPLES;        // per-frame mono samples
    static constexpr int kStereo = AUDIO_SAMPLES_TOTAL;

    enum class State { PICK, RUN, DEAD };
    State state_{State::DEAD};

    TFT_eSPI* screen_{nullptr};
    volui::VolumeOverlay* overlay_{nullptr};
    input::Buttons* buttons_{nullptr};
    audio::Audio* audio_{nullptr};

    char roms_[kMaxRoms][kNameMax];
    bool saves_[kMaxRoms]{};    // the ROM has a save on SD
    ui::RomList list_;
    ui::KeyRepeat key_up_, key_down_;
    int rom_count_{0};
    int selected_{0};
    bool dirty_{true};
    input::ButtonState prev_{};

    // gb_s holds WRAM/VRAM and is touched on every single emulated
    // instruction/pixel; it must live in fast internal RAM. As a plain
    // embedded member, GbScene's total size can cross ESP32 Arduino's
    // PSRAM-auto-routing threshold and land the whole object -- gb_s
    // included -- in slow PSRAM. Allocating it separately with
    // MALLOC_CAP_INTERNAL keeps it off PSRAM regardless of GbScene's size.
    struct gb_s* gb_{nullptr};
    struct minigb_apu_ctx apu_;
    uint8_t* rom_{nullptr};
    uint8_t* cart_ram_{nullptr};
    uint32_t rom_size_{0};
    uint32_t save_size_{0};
    char sav_path_[kNameMax + 8]{};
    volatile bool sram_dirty_{false};
    volatile uint32_t sram_dirty_at_{0};      // last write
    volatile uint32_t sram_dirty_since_{0};   // first write since the last save
    volatile uint32_t sram_write_bytes_{0};   // writes in the current RAM-enabled window
    volatile uint8_t  sram_banks_touched_{0}; // bitmask of cart_ram_bank written this window
    bool prev_en_ram_{false};
    uint32_t saved_hash_{0};   // owned by the save writer task once running

    // SD writes run on a separate low-priority task (save_task_loop) so a
    // save never stalls emulation: the emulator only snapshots cart RAM into
    // save_buf_ and notifies it. A save requested while one is in flight is
    // remembered and taken (with the then-current RAM) once it finishes, so
    // games that save several times in a row cost one or two writes.
    uint8_t* save_buf_{nullptr};
    TaskHandle_t save_task_{nullptr};
    volatile bool save_busy_{false};
    bool save_pending_{false};
    const char* save_why_{""};
    const char* save_pending_why_{""};

    // A real in-game save writes a large burst (a good fraction of the cart's
    // SRAM, and/or to a bank other than 0) and then disables cart RAM: saved
    // right away. Smaller bank-0-only bursts are scratch use (e.g. Pokemon
    // Gen 1 sprite decompression) and wait for the quiet rule below. The byte
    // threshold scales with the cart's save size (see save_burst_threshold()):
    // fixed at 4096 for large multi-bank saves (Pokemon), but proportionally
    // smaller for carts with little SRAM (e.g. MBC2's ~512 bytes), which would
    // otherwise never clear a fixed 4096-byte bar.
    static constexpr uint32_t kSaveBurstBytesMax = 4096;
    static constexpr uint32_t kSaveBurstBytesMin = 64;
    // Games that keep cart RAM enabled all the time (Wario Land II enables it
    // at power-on and never disables it) never close a window: their RAM is
    // saved once it has changed and then gone kSaveQuietMs without a write,
    // or, if it keeps being written, every kSaveMaxAgeMs. (This was a single
    // 2-minute quiet period, which Wario Land II's autosaves practically
    // never met: its saves were lost.) Writes go out only if the RAM differs
    // from what is on disk, on the background writer.
    static constexpr uint32_t kSaveQuietMs = 3000;
    static constexpr uint32_t kSaveMaxAgeMs = 60000;

    uint32_t save_burst_threshold() const {
      uint32_t t = save_size_ / 4;
      if (t < kSaveBurstBytesMin) t = kSaveBurstBytesMin;
      if (t > kSaveBurstBytesMax) t = kSaveBurstBytesMax;
      if (t > save_size_) t = save_size_;   // never unreachable on tiny carts
      return t;
    }
    uint16_t pal_[4]{};        // DMG shade -> big-endian RGB565
    FramePusher pusher_;
    StreamBufferHandle_t audio_ring_{nullptr};
    TaskHandle_t emu_task_{nullptr};
#ifdef GB_LINK
    // measured: ~2.1KB used (Pokemon Yellow, the link's rx wait included);
    // internal RAM is short with Wi-Fi up
    static constexpr uint32_t kEmuStack = 6144;     // bytes
#else
    static constexpr uint32_t kEmuStack = 20480;    // bytes
#endif
    static constexpr uint32_t kSaveStack = 6144;
#ifdef GB_LINK
    StackType_t* emu_stack_{nullptr};
    StackType_t* save_stack_{nullptr};
    StaticTask_t* emu_tcb_{nullptr};
    StaticTask_t* save_tcb_{nullptr};
#endif
    int16_t last_sample_{0};

    // APU scratch: kept off the emulator task's stack.
    int16_t apu_stereo_[kStereo];
    int16_t apu_mono_[kMono];

    /* ---- SD / PICK ---- */

    void scan_roms() {
      rom_count_ = ui::scan_roms("/gb", {".gb", ".gbc"}, roms_[0], sizeof(roms_[0]), kMaxRoms, saves_, ".sav");
    }

    // Returns non-null to switch away (back to the game-select screen).
    Scene* tick_pick(Context& ctx) {
      if (dirty_) { list_.draw(selected_, ctx.power.status()); dirty_ = false; }
      input::ButtonState b = ctx.buttons.get();
      if (b.A && !prev_.A) { start_emu(ctx); prev_ = b; return nullptr; }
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

    /* ---- Peanut-GB callbacks (priv == this) ----
     *
     * These run on the emulator task, cb_rom/cb_ram_r/cb_ram_w up to millions
     * of times per second (every ROM/RAM access from the CPU core, which is
     * itself built at -O3). This whole file, though, is pulled into the same
     * translation unit as tetris/audio (via yomogame.h) at the project's
     * default optimization -- a blanket #pragma GCC optimize here would leak
     * into that unrelated code exactly like the -O2-caused Tetris regression
     * we hit earlier, so these are opted in individually via the `optimize`
     * function attribute instead, which is scoped to just the function. */

    static uint8_t cb_rom(struct gb_s* g, const uint_fast32_t a) __attribute__((optimize("O2"))) {
      return static_cast<GbScene*>(g->direct.priv)->rom_[a];
    }
    static uint8_t cb_ram_r(struct gb_s* g, const uint_fast32_t a) __attribute__((optimize("O2"))) {
      return static_cast<GbScene*>(g->direct.priv)->cart_ram_[a];
    }
    static void cb_ram_w(struct gb_s* g, const uint_fast32_t a, const uint8_t v) __attribute__((optimize("O2"))) {
      GbScene* self = static_cast<GbScene*>(g->direct.priv);
      self->cart_ram_[a] = v;
      uint32_t now = millis();
      if (!self->sram_dirty_) self->sram_dirty_since_ = now;
      self->sram_dirty_ = true;
      self->sram_dirty_at_ = now;
      if (self->sram_write_bytes_ < 0x40000) self->sram_write_bytes_++;
      self->sram_banks_touched_ |= (uint8_t)(1u << (g->cart_ram_bank & 7));
    }
    static void cb_err(struct gb_s*, const enum gb_error_e e, const uint16_t a) {
      Serial.printf("[gb] fatal error %d @ %04x\n", (int)e, a);
      for (;;) vTaskDelay(portMAX_DELAY);   // gb_error must not return
    }
    static void cb_line(struct gb_s* g, const uint8_t* px, const uint_fast8_t line) __attribute__((optimize("O2"))) {
      GbScene* self = static_cast<GbScene*>(g->direct.priv);
      uint16_t* dst = self->pusher_.back() + (int)line * GBW;
      if (g->cgb.cgbMode) {
        // CGB: px[] indexes the 64-entry palette RAM (BG 0x00-0x1F, OBJ
        // 0x20-0x3F), already stored as big-endian RGB565 (gb_config.h).
        // Read at draw time since games rewrite palettes mid-frame.
        const uint16_t* fix = g->cgb.fixPalette;
        for (int x = 0; x < GBW; x++) dst[x] = fix[px[x] & 0x3F];
      } else {
        for (int x = 0; x < GBW; x++) dst[x] = self->pal_[px[x] & 3];
      }
    }

    /* ---- audio source (runs on the core-0 audio task) ---- */

    static void audio_fill(void* ctx, int16_t* buf, int frames) {
      GbScene* self = static_cast<GbScene*>(ctx);
      size_t want = (size_t)frames * sizeof(int16_t);
      size_t got = self->audio_ring_
                     ? xStreamBufferReceive(self->audio_ring_, buf, want, 0) : 0;
      int n = got / sizeof(int16_t);
      int16_t hold = n > 0 ? buf[n - 1] : self->last_sample_;
      for (int i = n; i < frames; i++) buf[i] = hold;
      self->last_sample_ = buf[frames - 1];
    }

    /* ---- RUN ---- */

    static uint16_t mk565(uint8_t r, uint8_t g, uint8_t b) {
      uint16_t c = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
      return (uint16_t)((c << 8) | (c >> 8));   // big-endian (matches FramePusher)
    }

    void start_emu(Context& ctx) {
      char path[kNameMax + 8];
      snprintf(path, sizeof(path), "/gb/%s", roms_[selected_]);

      // gb_s must be in internal RAM (see gb_ above) and is ~50KB with GBC
      // support (32KB WRAM + 16KB VRAM), so claim it before the ROM, which
      // would otherwise take the internal RAM first and can live in PSRAM.
      gb_ = (struct gb_s*)heap_caps_malloc(sizeof(struct gb_s), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (!gb_) { fail(ctx, "GB ALLOC FAILED"); return; }
#ifdef GB_LINK
      // The tasks' stacks next, while internal RAM is still in one piece:
      // once Wi-Fi, the save file and the ROM have had theirs, enough may
      // be free in total but not 20KB in one block (Pokemon Yellow: 26KB
      // free, emu task failed).
      emu_stack_ = (StackType_t*)heap_caps_malloc(kEmuStack, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      emu_tcb_ = (StaticTask_t*)heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      save_stack_ = (StackType_t*)heap_caps_malloc(kSaveStack, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      save_tcb_ = (StaticTask_t*)heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (!emu_stack_ || !emu_tcb_ || !save_stack_ || !save_tcb_) { fail(ctx, "OUT OF MEMORY (STACKS)"); return; }
#endif

      File f = SD.open(path, FILE_READ);
      if (!f) { fail(ctx, "ROM OPEN FAILED"); return; }
      rom_size_ = f.size();
      // ROM is read on every opcode fetch: prefer fast internal RAM, fall back
      // to PSRAM for large carts.
#ifdef GB_LINK
      // keep Wi-Fi's RAM free (the cable can go in at any time), and room
      // for it to work
      if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= rom_size_ + kLinkReserve)
#endif
      rom_ = (uint8_t*)heap_caps_malloc(rom_size_, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (!rom_) rom_ = (uint8_t*)heap_caps_malloc(rom_size_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!rom_) { f.close(); fail(ctx, "ROM ALLOC FAILED"); return; }
      f.read(rom_, rom_size_);
      f.close();

      char title[17] = {0};
      {
        for (int i = 0; i < 16; i++) { uint8_t c = rom_[0x134 + i]; title[i] = (c >= 32 && c < 127) ? c : ' '; }
        uint8_t cgb = rom_[0x143];   // 0x80 = CGB-enhanced, 0xC0 = CGB-only
        Serial.printf("[gb] '%s'  CGB=%02x (%s)  MBC=%02x  size=%u\n",
                      title, cgb,
                      cgb == 0xC0 ? "GBC only" :
                      cgb == 0x80 ? "GBC enhanced" : "DMG",
                      rom_[0x147], (unsigned)rom_size_);
      }

      enum gb_init_error_e e = gb_init(gb_, &cb_rom, &cb_ram_r, &cb_ram_w, &cb_err, this);
      if (e != GB_INIT_NO_ERROR) {
        Serial.printf("[gb] gb_init error %d\n", (int)e);
        fail(ctx, e == GB_INIT_CARTRIDGE_UNSUPPORTED ? "UNSUPPORTED CART" : "GB INIT FAILED");
        return;
      }
      // Let the core index the ROM directly (no callback per opcode fetch).
      // Only when the image covers every bank the header declares, since the
      // core masks bank numbers by that count, not by the file size.
      if (rom_size_ >= (uint32_t)(gb_->num_rom_banks_mask + 1) * 0x4000) gb_->direct.rom = rom_;

      save_size_ = gb_get_save_size(gb_);
      cart_ram_ = (uint8_t*)heap_caps_malloc(save_size_ ? save_size_ : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (cart_ram_ && save_size_) memset(cart_ram_, 0, save_size_);

      // <rom>.sav next to the ROM: load prior save, arm autosave.
      if (save_size_) {
        make_sav_path(path);
        File sf = SD.open(sav_path_, FILE_READ);
        if (sf) {
          uint32_t n = sf.size() < save_size_ ? sf.size() : save_size_;
          sf.read(cart_ram_, n);
          sf.close();
          Serial.printf("[gb] loaded %s (%u bytes)\n", sav_path_, (unsigned)n);
        }
        saved_hash_ = hash(cart_ram_, save_size_);
      }

      gb_init_lcd(gb_, &cb_line);
#ifdef GB_LINK
      link::attach(gb_, title);
      menu_gen_ = ctx.audio.menu_generation();
      pusher_.set_link_mark(&link_mark);
#ifdef GB_AUTOSTART
      link::begin_radio();   // development builds: the cable is in from the start
#endif
#endif
      minigb_apu_audio_init(&apu_);
      gb_bind_apu(&apu_);

      pal_[0] = mk565(0xE0, 0xF8, 0xD0);   // DMG green, lightest -> darkest
      pal_[1] = mk565(0x88, 0xC0, 0x70);
      pal_[2] = mk565(0x34, 0x68, 0x56);
      pal_[3] = mk565(0x08, 0x18, 0x20);

      // ~185ms of slack @ 22050Hz mono (same size NES uses): absorbs the emu
      // task's occasional heavier frames (ROM bank switches) without an
      // audible underrun, without adding much input-to-audio lag.
#ifdef GB_LINK
      // in PSRAM: the internal RAM is short with Wi-Fi up
      {
        static StaticStreamBuffer_t ring_ctl;
        uint8_t* ring_mem = (uint8_t*)heap_caps_malloc(8192 + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        audio_ring_ = ring_mem ? xStreamBufferCreateStatic(8192, 1, ring_mem, &ring_ctl) : nullptr;
      }
#else
      audio_ring_ = xStreamBufferCreate(8192, 1);
#endif
      if (!audio_ring_) { fail(ctx, "OUT OF MEMORY (AUDIO)"); return; }
      ctx.audio.set_source(&audio_fill, this);

      screen_->fillScreen(TFT_BLACK);   // wipe the ROM picker
      pusher_.begin(*screen_, overlay_, GBW, GBH, OUTW, OUTH, OFFX, OFFY, &ctx.power);
      state_ = State::RUN;
      // Background save writer on core 0 at low priority (below the panel
      // push). Without its buffer, saves fall back to writing inline.
      if (save_size_) {
        save_buf_ = (uint8_t*)heap_caps_malloc(save_size_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#ifdef GB_LINK
        if (save_buf_)
          save_task_ = xTaskCreateStaticPinnedToCore(&save_trampoline, "gbsave", kSaveStack, this, 1, save_stack_, save_tcb_, 0);
#else
        if (save_buf_ &&
            xTaskCreatePinnedToCore(&save_trampoline, "gbsave", kSaveStack, this, 1, &save_task_, 0) != pdPASS)
          save_task_ = nullptr;
#endif
      }
#ifdef GB_LINK
      emu_task_ = xTaskCreateStaticPinnedToCore(&trampoline, "gb", kEmuStack, this, 2, emu_stack_, emu_tcb_, 1);
      if (!emu_task_) {
#else
      if (xTaskCreatePinnedToCore(&trampoline, "gb", kEmuStack, this, 2, &emu_task_, 1) != pdPASS) {
#endif
        Serial.printf("[gb] emu task: out of memory (internal free %u)\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        fail(ctx, "OUT OF MEMORY");
        return;
      }
#ifdef GB_LINK
      Serial.printf("[gblink] running (cable out), internal free %u (largest %u)\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                    heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#endif
    }

    void fail(Context& ctx, const char* msg) {
      ctx.screen.fillScreen(TFT_BLACK);
      ctx.screen.setTextDatum(MC_DATUM);
      ctx.screen.setTextColor(TFT_WHITE, TFT_BLACK);
      ctx.screen.drawString(msg, SCREEN_W / 2, SCREEN_H / 2, 1);
      state_ = State::DEAD;
    }

    /* ---- battery save (<rom>.sav on SD) ---- */

    void make_sav_path(const char* rom_path) {
      strncpy(sav_path_, rom_path, sizeof(sav_path_) - 1);
      sav_path_[sizeof(sav_path_) - 1] = '\0';
      char* dot = strrchr(sav_path_, '.');
      char* slash = strrchr(sav_path_, '/');
      if (dot && (!slash || dot > slash)) *dot = '\0';
      strncat(sav_path_, ".sav", sizeof(sav_path_) - strlen(sav_path_) - 1);
    }

    static uint32_t hash(const uint8_t* p, uint32_t n) {
      uint32_t h = 2166136261u;                    // FNV-1a
      for (uint32_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
      return h;
    }

    // Runs on the emulator task, once per frame. Persists cart RAM to SD at
    // once when the game finishes a real save (it disables cart RAM after a
    // large write burst: several KB, or any bank past 0), and otherwise once
    // the RAM has gone quiet after a change (kSaveQuietMs; kSaveMaxAgeMs if
    // it never does), which covers games that never toggle the enable bit.
    // The SD card is on its own SPI bus (HSPI), so the background write does
    // not contend with the display.
    void poll_save() {
      if (!save_size_) return;

      if (save_pending_ && !save_busy_) {        // a save queued behind the last write
        save_pending_ = false;
        commit_save(save_pending_why_);
      }

      const bool en = gb_->enable_cart_ram;
      if (en && !prev_en_ram_) {                 // RAM-enabled window opened
        sram_write_bytes_ = 0;
        sram_banks_touched_ = 0;
      } else if (!en && prev_en_ram_) {          // window closed -> maybe a save
        const bool looks_like_save = (sram_banks_touched_ & ~1u) != 0 ||
                                     sram_write_bytes_ >= save_burst_threshold();
        if (looks_like_save) commit_save("in-game save");
      }
      prev_en_ram_ = en;

      if (sram_dirty_) {
        uint32_t now = millis();
        if (now - sram_dirty_at_ > kSaveQuietMs) commit_save("quiet");
        else if (now - sram_dirty_since_ > kSaveMaxAgeMs) commit_save("periodic");
      }
    }

    // Emulator task: snapshot cart RAM and hand it to the writer task.
    void commit_save(const char* why) {
      sram_dirty_ = false;
      if (!save_task_) { write_save(cart_ram_, why); return; }   // no writer: write inline
      if (save_busy_) { save_pending_ = true; save_pending_why_ = why; return; }
      memcpy(save_buf_, cart_ram_, save_size_);
      save_why_ = why;
      save_busy_ = true;
      xTaskNotifyGive(save_task_);
    }

    static void save_trampoline(void* p) { static_cast<GbScene*>(p)->save_task_loop(); }

    void save_task_loop() {
      for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        write_save(save_buf_, save_why_);
        save_busy_ = false;
      }
    }

    // Writes one snapshot to <rom>.sav unless it matches what is on disk.
    // Overwrites the existing file in place ("r+") rather than deleting and
    // recreating it, which avoids the FAT directory/cluster updates.
    void write_save(const uint8_t* data, const char* why) {
      uint32_t h = hash(data, save_size_);
      if (h == saved_hash_) return;                    // nothing new on disk

      uint32_t t0 = millis();
      File f = SD.open(sav_path_, "r+");
      if (!f) f = SD.open(sav_path_, FILE_WRITE);      // first save: create it
      if (!f) { Serial.printf("[gb] save open failed: %s\n", sav_path_); return; }
      f.seek(0);
      size_t w = f.write(data, save_size_);
      f.close();
      if (w == save_size_) {
        saved_hash_ = h;
        Serial.printf("[gb] saved %s (%s, %lu ms)\n", sav_path_, why, (unsigned long)(millis() - t0));
      } else {
        Serial.printf("[gb] save short write %u/%u\n", (unsigned)w, (unsigned)save_size_);
      }
    }

    static void trampoline(void* p) { static_cast<GbScene*>(p)->emu_loop(); }

    void emu_loop() __attribute__((optimize("O2"))) {
      for (;;) {
#ifdef GB_LINK
        if (audio_->menu_generation() != menu_gen_) run_menu();
#endif
        // Rate-limit input polling to >=12ms so Button::read()'s 10ms debounce
        // always has a window, even when the loop runs fast (startup / after an
        // SD save drains the audio ring).
        uint32_t now = millis();
        if (now - btn_last_ms_ >= 12) { btn_cache_ = buttons_->get(); btn_last_ms_ = now; }
        const input::ButtonState& b = btn_cache_;

        uint8_t jp = 0xFF;
        if (b.A)      jp &= ~JOYPAD_A;
        if (b.B)      jp &= ~JOYPAD_B;
        if (b.SELECT) jp &= ~JOYPAD_SELECT;
        if (b.START)  jp &= ~JOYPAD_START;
        if (b.RIGHT)  jp &= ~JOYPAD_RIGHT;
        if (b.LEFT)   jp &= ~JOYPAD_LEFT;
        if (b.UP)     jp &= ~JOYPAD_UP;
        if (b.DOWN)   jp &= ~JOYPAD_DOWN;
#ifdef GB_AUTOPRESS
        // development: scripted presses (Tetris: 2PLAYER, then START through
        // the music / height screens into a game), 6 frames each
        {
          static uint32_t frame = 0;
          static const struct { uint32_t at; uint8_t key; } script[] = {
            {180, JOYPAD_RIGHT}, {240, JOYPAD_START}, {420, JOYPAD_START},
            {600, JOYPAD_START}, {780, JOYPAD_START}, {960, JOYPAD_START},
          };
          for (const auto& k : script)
            if (frame >= k.at && frame < k.at + 6) jp &= ~k.key;
          frame++;
        }
#endif
        gb_->direct.joypad = jp;

        // Auto frame skip. The audio ring's fill level says whether we keep
        // up: the blocking send below keeps it near full while emulation is
        // faster than real time, and it drains when we fall behind (e.g. CGB
        // double-speed games, which need twice the CPU emulation per frame).
        // When it runs low, skip rendering every other frame; resume full
        // rendering once it has refilled (hysteresis avoids flapping).
        size_t queued = xStreamBufferBytesAvailable(audio_ring_);
        if (!gb_->direct.frame_skip && queued < kSkipOnBytes) gb_->direct.frame_skip = true;
        else if (gb_->direct.frame_skip && queued > kSkipOffBytes) gb_->direct.frame_skip = false;
        // Lines 0-143 of this frame render iff frame_skip_count is set now
        // (Peanut-GB only flips it at VBLANK, which ends gb_run_frame).
        const bool drawn = !gb_->direct.frame_skip || gb_->display.frame_skip_count;

        uint32_t t0 = micros();
        gb_run_frame(gb_);
        uint32_t emu_us = micros() - t0;
        perf_emu_us_ += emu_us;
        // A skipped frame left the back buffer untouched: don't flip to the
        // older front buffer (that would show a stale frame / judder).
        pusher_.frame_done();
        if (drawn) pusher_.present(); else { perf_skipped_++; perf_skip_us_ += emu_us; }
        log_perf();

        minigb_apu_audio_callback(&apu_, apu_stereo_);
        for (int i = 0; i < kMono; i++)
          apu_mono_[i] = (int16_t)(((int32_t)apu_stereo_[2 * i] + apu_stereo_[2 * i + 1]) / 2);
        // Blocking send: when the ring is full this paces the emulator to the
        // audio drain rate (= native Game Boy speed).
        xStreamBufferSend(audio_ring_, apu_mono_, sizeof(apu_mono_), portMAX_DELAY);

        poll_save();
#ifdef GB_LINK
        link::tick();
#endif

        // The ring-send above yields when the emulator is keeping up; this is
        // just WDT insurance for when it is not.
        if ((++yield_ctr_ & 7) == 0) vTaskDelay(1);
      }
    }
    // Audio ring thresholds for auto frame skip, in bytes (one GB frame of
    // mono audio is kMono * 2 = ~740 bytes; the ring holds 8192).
#ifdef GB_LINK
    // Wi-Fi itself (~21KB measured, begin_radio) + its working room (it
    // stalls with ESP_ERR_ESPNOW_NO_MEM below ~25KB free) + headroom
    static constexpr size_t kLinkReserve = 88 * 1024;
#endif
    static constexpr size_t kSkipOnBytes  = kMono * 2 * 3;   // < ~3 frames buffered
    static constexpr size_t kSkipOffBytes = kMono * 2 * 8;   // > ~8 frames buffered

    // Serial perf log every ~5 s: emulated fps (60 = full speed), average
    // gb_run_frame time (budget ~16.7 ms) overall and split into rendered vs
    // skipped frames (their difference is the cost of rendering a frame),
    // and how many frames had rendering skipped.
    uint32_t perf_t0_{0}, perf_frames_{0}, perf_skipped_{0};
    uint32_t perf_emu_us_{0}, perf_skip_us_{0};
    void log_perf() {
      perf_frames_++;
      uint32_t now = millis();
      if (perf_t0_ == 0) { perf_t0_ = now; return; }
      uint32_t dt = now - perf_t0_;
      if (dt < 5000) return;
      uint32_t drawn = perf_frames_ - perf_skipped_;
      Serial.printf("[gb] %.1f fps  emu %lu us/frame (drawn %lu, skipped %lu)  skipped %lu/%lu  %s%s\n",
                    perf_frames_ * 1000.0f / dt,
                    (unsigned long)(perf_emu_us_ / perf_frames_),
                    (unsigned long)(drawn ? (perf_emu_us_ - perf_skip_us_) / drawn : 0),
                    (unsigned long)(perf_skipped_ ? perf_skip_us_ / perf_skipped_ : 0),
                    (unsigned long)perf_skipped_, (unsigned long)perf_frames_,
                    gb_->cgb.cgbMode ? "CGB" : "DMG",
                    gb_->cgb.doubleSpeed ? " double-speed" : "");
#ifdef GB_LINK
      link::log_stats();
      Serial.printf("[gblink] internal free %u (largest %u), stack headroom emu %u save %u\n",
                    heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                    (unsigned)uxTaskGetStackHighWaterMark(emu_task_),
                    save_task_ ? (unsigned)uxTaskGetStackHighWaterMark(save_task_) : 0u);
#endif
      perf_t0_ = now;
      perf_frames_ = perf_skipped_ = perf_emu_us_ = perf_skip_us_ = 0;
    }

#ifdef GB_LINK
    /* ---- in-game menu: the link cable (both volume buttons) ----
     *
     * Runs on the emulator task, so the game is paused while it shows (the
     * menus' cursor sound is the audio source meanwhile). Drawn straight on the
     * panel once the display task is idle; the next frame paints over it. */

    uint32_t menu_gen_{0};

    static uint8_t link_mark() {
      switch (link::status()) {
        case link::Status::Connected: return 2;
        case link::Status::Searching: return 1;
        default: return 0;
      }
    }

    static constexpr int kMenuW = 220, kMenuH = 124;
    static constexpr int kMenuX = OFFX + (OUTW - kMenuW) / 2;
    static constexpr int kMenuY = OFFY + (OUTH - kMenuH) / 2;
    static constexpr uint16_t kMenuBg = TFT_NAVY;

    void menu_text(int row_y, const char* text, uint16_t color, int datum = ML_DATUM) {
      TFT_eSPI& s = *screen_;
      s.fillRect(kMenuX + 2, row_y - 9, kMenuW - 4, 18, kMenuBg);
      s.setTextDatum(datum);
      s.setTextColor(color, kMenuBg);
      s.drawString(text, datum == MC_DATUM ? kMenuX + kMenuW / 2 : kMenuX + 14, row_y, 2);
    }

    void run_menu() {
      menu_gen_ = audio_->menu_generation();
      ui::MenuSound::get().attach(*audio_);   // the cursor sound; the game's is paused
      pusher_.wait_idle();
      TFT_eSPI& s = *screen_;
      s.fillRect(kMenuX, kMenuY, kMenuW, kMenuH, kMenuBg);
      s.drawRect(kMenuX, kMenuY, kMenuW, kMenuH, TFT_WHITE);
      menu_text(kMenuY + 14, "LINK CABLE", TFT_YELLOW, MC_DATUM);
      s.setTextDatum(MC_DATUM);
      s.setTextColor(TFT_LIGHTGREY, kMenuBg);
      s.drawString("A: SELECT   B: BACK", kMenuX + kMenuW / 2, kMenuY + kMenuH - 10, 1);

      int sel = 0;            // 0: the cable, 1: back to the game
      bool failed = false;    // Wi-Fi didn't start
      int shown_sel = -1;
      link::Status shown_st = link::Status::Off;
      char shown_status[40] = "?";
      input::ButtonState prev = buttons_->get();
      for (;;) {
        input::ButtonState b = buttons_->get();
        bool close = false;
        if (b.UP && !prev.UP && sel > 0) { sel--; ui::MenuSound::get().cursor(); }
        if (b.DOWN && !prev.DOWN && sel < 1) { sel++; ui::MenuSound::get().cursor(); }
        if (b.A && !prev.A) {
          if (sel == 1) close = true;
          else if (link::status() == link::Status::Off) failed = !link::begin_radio();
          else { link::end_radio(); failed = false; }
        }
        if (b.B && !prev.B) close = true;
        if (audio_->menu_generation() != menu_gen_) { menu_gen_ = audio_->menu_generation(); close = true; }
        prev = b;
        if (close) break;
        link::tick();   // HELLO, so the other side finds us while we wait here

        link::Status ls = link::status();
        if (sel != shown_sel || ls != shown_st) {
          char row[32];
          snprintf(row, sizeof(row), "%s CABLE:  %s", sel == 0 ? ">" : " ", ls == link::Status::Off ? "OUT" : "IN");
          menu_text(kMenuY + 40, row, TFT_WHITE);
          menu_text(kMenuY + 62, sel == 1 ? "> BACK TO GAME" : "  BACK TO GAME", TFT_WHITE);
          shown_sel = sel;
          shown_st = ls;
        }
        char status[40];
        uint16_t color = TFT_LIGHTGREY;
        if (failed) { snprintf(status, sizeof(status), "WI-FI FAILED"); color = TFT_RED; }
        else if (ls == link::Status::Off) snprintf(status, sizeof(status), "NOT CONNECTED");
        else if (ls == link::Status::Searching) snprintf(status, sizeof(status), "SEARCHING...");
        else {
          const char* peer = link::peer_title();
          snprintf(status, sizeof(status), "PEER: %s", peer[0] ? peer : "?");
          color = TFT_GREEN;
        }
        if (strcmp(status, shown_status) != 0) {
          menu_text(kMenuY + 88, status, color);
          strcpy(shown_status, status);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
      }
      // don't hand the game the press that closed the menu
      for (input::ButtonState b = buttons_->get(); b.A || b.B; b = buttons_->get()) vTaskDelay(pdMS_TO_TICKS(10));
      btn_cache_ = buttons_->get();
      btn_last_ms_ = millis();
      gb_->direct.frame_skip = false;   // paint over the menu with the next frame
      audio_->set_source(&audio_fill, this);
    }
#endif

    uint32_t yield_ctr_{0};
    input::ButtonState btn_cache_{};
    uint32_t btn_last_ms_{0};
};

} // namespace gb
} // namespace yomogame
