// SNES benchmark firmware (PlatformIO env "snesbench"): runs the yomogame
// SNES core (src/snes) on the device over the windows in
// tools/snes/bench/windows.txt, starting from the save states made by
// tools/snes/bench/make_states.sh (embedded in flash) with the ROMs read from
// SD /snes/. Per window it prints wall time per frame, the split between
// CPU / PPU / APU / DMA, and the video/audio hashes, which must equal
// tools/snes/bench/window_golden.txt for the run to count.
//
// Output lines (115200 baud):
//   RESULT <name> frames=N avg=..ms max=..ms fps=.. cpu=..ms ppu=..ms apu=..ms dma=..ms vhash=.. ahash=..
//      per frame: opcodes=.. reads=.. ...                      (CPU-side event counts)
//      core0 render: total=..ms bg=.. win=.. comp=.. color=..  (line rendering on the other core)
//      ppu: obj=..ms bg=..ms win=..ms comp=..ms color=..ms   (the ppu total on this core, split)
#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <esp_heap_caps.h>
#include <xtensa/hal.h>

#include "../board.h"
#include "../nes/hw_config.h"
#include "core_prof.h"

#define EMBED(sym) \
  extern const uint8_t _binary_tools_snes_bench_##sym##_start[]; \
  extern const uint8_t _binary_tools_snes_bench_##sym##_end[];
EMBED(states_smw_lss) EMBED(states_cmm_lss) EMBED(states_sdk_lss) EMBED(states_smwt_lss)
EMBED(smw_txt) EMBED(cmm_txt) EMBED(sdk_txt)
#define BLOB(sym) _binary_tools_snes_bench_##sym##_start, _binary_tools_snes_bench_##sym##_end

struct Window {
  const char* name;
  const char* rom;            // on SD
  int first, frames;          // tools/snes/bench/windows.txt
  const uint8_t *state, *state_end;
  const uint8_t *input, *input_end;
};

static const Window kWindows[] = {
  {"smw", "/snes/Super Mario World.sfc", 2080, 120, BLOB(states_smw_lss), BLOB(smw_txt)},
  {"cmm", "/snes/Chou Makai Mura.sfc", 4700, 120, BLOB(states_cmm_lss), BLOB(cmm_txt)},
  {"sdk", "/snes/Super Donkey Kong.sfc", 3180, 120, BLOB(states_sdk_lss), BLOB(sdk_txt)},
  {"smwt", "/snes/Super Mario World.sfc", 600, 120, BLOB(states_smwt_lss), BLOB(smw_txt)},
};

static constexpr double kCyclesPerMs = 240000.0;
static constexpr int kAudioPerFrame = 534;   // as tools/snes/snesrun.c

static TFT_eSPI screen;
static bool async;   // PPU lines render on core 0, output fetched pipelined

// Core allocations (src/snes/snes_alloc.h): hot state in internal RAM,
// falling back to PSRAM (and saying so) when it doesn't fit. The big structs
// (WRAM, ARAM, VRAM: ~264KB together) only fit the largest free internal
// block if nothing small lands in it first, so allocations of 32KB and up
// are carved from an arena that takes that whole block; small ones use the
// normal heap. Nothing here is ever freed (one core instance for the run).
static uint8_t* arena;
static size_t arena_left;

extern "C" void* snes_alloc_fast(size_t n) {
  n = (n + 15) & ~(size_t)15;
  if (n >= 32768) {
    if (!arena) {
      arena_left = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) - 256;
      arena = (uint8_t*)heap_caps_malloc(arena_left, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (!arena) arena_left = 0;
    }
    if (n <= arena_left) {
      void* p = arena;
      arena += n;
      arena_left -= n;
      return p;
    }
  } else if (void* p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
    return p;
  }
  Serial.printf("   note: %u bytes fell back to PSRAM\n", (unsigned)n);
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
extern "C" void* snes_realloc_slow(void* p, size_t n) {
  return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
extern "C" void* snes_alloc_slow(size_t n) {
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// ---------------------------------------------------------------- crc32 (as snesrun.c)
static uint32_t crc_table[256];
static void crc_init() {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
    crc_table[i] = c;
  }
}
static uint32_t crc32_update(uint32_t crc, const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data;
  crc = ~crc;
  while (len--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
  return ~crc;
}

// One frame into the video hash, as snesrun.c: the CRC of the full
// 256 x SNESCORE_H frame with the rows below h black.
static uint32_t hash_frame(uint32_t vhash, const uint16_t* rows, int h) {
  static const uint16_t black[SNESCORE_W] = {};
  uint32_t crc = crc32_update(0, rows, (size_t)SNESCORE_W * h * 2);
  for (int y = h; y < SNESCORE_H; y++) crc = crc32_update(crc, black, sizeof(black));
  return crc32_update(vhash, &crc, sizeof(crc));
}

// ---------------------------------------------------------------- input script (as snesrun.c)
struct Event { int frame; uint16_t pad; };
static constexpr int kMaxEvents = 512;
static Event events[kMaxEvents];
static int nevents;

static uint16_t parse_buttons(char* s) {
  static const char* names[12] = {"B", "Y", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "A", "X", "L", "R"};
  if (strcmp(s, "-") == 0) return 0;
  uint16_t pad = 0;
  for (char* tok = strtok(s, "+"); tok; tok = strtok(nullptr, "+"))
    for (int i = 0; i < 12; i++)
      if (strcmp(tok, names[i]) == 0) pad |= 1 << i;
  return pad;
}

static void parse_input(const uint8_t* p, const uint8_t* end) {
  nevents = 0;
  char line[160];
  while (p < end && nevents < kMaxEvents) {
    int n = 0;
    while (p < end && *p != '\n') { if (n < (int)sizeof(line) - 1) line[n++] = *p; p++; }
    p++;
    line[n] = 0;
    if (char* h = strchr(line, '#')) *h = 0;
    int frame;
    char btn[128];
    if (sscanf(line, "%d %127s", &frame, btn) == 2) events[nevents++] = {frame, parse_buttons(btn)};
  }
}

// ---------------------------------------------------------------- run
static uint8_t* read_rom(const char* path, int* len) {
  File f = SD.open(path);
  if (!f) return nullptr;
  *len = f.size();
  uint8_t* buf = (uint8_t*)heap_caps_malloc(*len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) { f.close(); return nullptr; }
  for (int off = 0; off < *len;) {
    int n = f.read(buf + off, min(32768, *len - off));
    if (n <= 0) { free(buf); f.close(); return nullptr; }
    off += n;
  }
  f.close();
  return buf;
}

static void run_window(const Window& w) {
  Serial.printf("== %s: loading %s\n", w.name, w.rom);
  int len = 0;
  uint32_t t0 = millis();
  uint8_t* rom = read_rom(w.rom, &len);
  if (!rom) { Serial.printf("ERROR %s: cannot read %s\n", w.name, w.rom); return; }
  Serial.printf("   %d bytes in %lu ms\n", len, millis() - t0);
  if (!snescore_load_owned(rom, len)) { Serial.printf("ERROR %s: ROM load failed\n", w.name); return; }
  if (!snescore_load_state(w.state, w.state_end - w.state)) {
    Serial.printf("ERROR %s: state load failed\n", w.name);
    return;
  }
  parse_input(w.input, w.input_end);
  Serial.printf("   psram free %u, internal free %u\n",
                heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

  static uint16_t* frame = (uint16_t*)heap_caps_malloc(SNESCORE_W * SNESCORE_H * 2, MALLOC_CAP_SPIRAM);
  static int16_t audio[kAudioPerFrame * 2];
  uint64_t total = 0, part[SNES_PROF_N] = {}, count[SNES_CNT_N] = {};
  uint64_t render0[SNES_PROF_N];
  memcpy(render0, prof_acc0, sizeof(render0));
  uint32_t worst = 0, vhash = 0, ahash = 0;
  uint64_t wait = 0;
  int ev = 0;
  uint16_t pad = 0;

  for (int f = w.first; f < w.first + w.frames; f++) {
    while (ev < nevents && events[ev].frame <= f) pad = events[ev++].pad;
    snescore_set_pad(pad);

    memset(prof_acc, 0, sizeof(prof_acc));
    memset(snes_prof_count, 0, sizeof(snes_prof_count));
    uint32_t c0 = xthal_get_ccount();
    prof_begin();
    snescore_run_frame();
    prof_end();
    for (int i = 0; i < SNES_PROF_N; i++) part[i] += prof_acc[i];
    for (int i = 0; i < SNES_CNT_N; i++) count[i] += snes_prof_count[i];
    // Pipelined: the frame before this one (the render core may still be
    // drawing this one); the window's last frame is fetched after the loop.
    // Waiting for the render core counts toward the frame time.
    uint32_t c1 = xthal_get_ccount();
    int h = 0;
    const uint16_t* shown = nullptr;
    if (async) {
      shown = snescore_prev_frame_ref(&h);
    } else {
      h = snescore_frame(frame);
      shown = frame;
    }
    uint32_t c2 = xthal_get_ccount();
    uint32_t dt = c2 - c1 + (c1 - c0);
    wait += c2 - c1;
    total += dt;
    if (dt > worst) worst = dt;
    if (shown) vhash = hash_frame(vhash, shown, h);
    snescore_samples(audio, kAudioPerFrame);
    ahash = crc32_update(ahash, audio, sizeof(audio));

    if (shown && (f - w.first) % 10 == 0) {
      screen.setSwapBytes(true);
      screen.pushImage((SCREEN_W - SNESCORE_W) / 2, (SCREEN_H - h) / 2, SNESCORE_W, h, const_cast<uint16_t*>(shown));
    }
    if ((f - w.first + 1) % 60 == 0)
      Serial.printf("   frame %d: avg %.1f ms\n", f + 1, total / kCyclesPerMs / (f - w.first + 1));
    vTaskDelay(1);
  }
  if (async) {
    int h = snescore_frame(frame);
    vhash = hash_frame(vhash, frame, h);
  }

  double n = w.frames, avg = total / kCyclesPerMs / n;
  auto ms = [&](int b) { return part[b] / kCyclesPerMs / n; };
  Serial.printf("RESULT %s frames=%d avg=%.2fms max=%.2fms fps=%.2f cpu=%.2fms ppu=%.2fms apu=%.2fms dma=%.2fms vhash=%08lx ahash=%08lx\n",
                w.name, w.frames, avg, worst / kCyclesPerMs, 1000.0 / avg,
                ms(SNES_PROF_CPU),
                ms(SNES_PROF_PPU) + ms(SNES_PROF_OBJ) + ms(SNES_PROF_BG) + ms(SNES_PROF_WIN) + ms(SNES_PROF_COMP),
                ms(SNES_PROF_APU), ms(SNES_PROF_DMA), (unsigned long)vhash, (unsigned long)ahash);
  auto per = [&](int c) { return (double)count[c] / n; };
  Serial.printf("   per frame: opcodes=%.0f reads=%.0f writes=%.0f idles=%.0f slowreads=%.0f slowwrites=%.0f fullsteps=%.0f spcops=%.0f\n",
                per(SNES_CNT_OPCODE), per(SNES_CNT_READ), per(SNES_CNT_WRITE), per(SNES_CNT_IDLE),
                per(SNES_CNT_SLOWREAD), per(SNES_CNT_SLOWWRITE), per(SNES_CNT_FULLSTEP), per(SNES_CNT_SPCOP));
  auto ms0 = [&](int b) { return (prof_acc0[b] - render0[b]) / kCyclesPerMs / n; };
  Serial.printf("   waiting for core0 at frame end: %.2fms\n", wait / kCyclesPerMs / n);
  Serial.printf("   core0 render: total=%.2fms bg=%.2fms win=%.2fms comp=%.2fms color=%.2fms\n",
                ms0(SNES_PROF_PPU) + ms0(SNES_PROF_BG) + ms0(SNES_PROF_WIN) + ms0(SNES_PROF_COMP),
                ms0(SNES_PROF_BG), ms0(SNES_PROF_WIN), ms0(SNES_PROF_COMP), ms0(SNES_PROF_PPU));
  Serial.printf("   ppu: obj=%.2fms bg=%.2fms win=%.2fms comp=%.2fms color=%.2fms\n",
                ms(SNES_PROF_OBJ), ms(SNES_PROF_BG), ms(SNES_PROF_WIN), ms(SNES_PROF_COMP), ms(SNES_PROF_PPU));
}

void setup() {
  Serial.begin(115200);
  delay(2000);   // let the host's monitor attach to USB CDC
  screen.init();
  screen.setRotation(1);
  screen.fillScreen(TFT_BLACK);
  digitalWrite(TFT_BL, HIGH);

  Serial.println("snesbench: yomogame SNES core");
  Serial.printf("   internal free %u, largest block %u\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  crc_init();
  if (!SD.begin(SD_CS, sd_spi_bus(), 10000000)) {
    Serial.printf("ERROR %s\n", sd_mount_error());
    return;
  }
  if (!snescore_init()) { Serial.println("ERROR core init"); return; }
  // PPU lines render on core 0 (the emulation runs here, on core 1). The
  // worker spins waiting for lines, so core 0's idle-task watchdog is off;
  // at priority 1 the system tasks there (USB CDC etc.) still preempt it.
  if (void* h = snescore_async_enable()) {
    async = true;
    disableCore0WDT();
    xTaskCreatePinnedToCore([](void* h) { snescore_async_worker(h); }, "ppu", 4096, h, 1, nullptr, 0);
    Serial.println("   PPU lines render on core 0");
  }
  Serial.printf("   arena left %u, internal free %u\n", (unsigned)arena_left, heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  for (const Window& w : kWindows) run_window(w);
  Serial.println("== micro (cycles per call)");
  bench_micro([](const char* name, double c) { Serial.printf("MICRO %s: %.1f\n", name, c); });
  Serial.println("DONE");
}

void loop() { delay(1000); }
