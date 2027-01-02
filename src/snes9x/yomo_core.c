// snescore.h on top of snes9x (the ndssfc/CATSFC lineage, as ported to the
// RP2350 by pico-snesplus), plus the port functions snes9x expects.
//
// The core draws a frame while it emulates it, a block of lines at a time
// (whenever the PPU's state changes, and at the frame's end). Each block is
// drawn by both cores (gfx.c, s9x_render_block): the emulation core and a
// helper (snescore_async_worker) take its strip-sized chunks in turn. The
// audio is mixed by whoever asks, from the DSP's state at that moment
// (snescore_mix_mono, under port_sound_lock: pico-snesplus's MIX_ON_CORE1).
//
// Rendering goes through pico-snesplus's strip renderer (RENDER_TO_FB): the
// screen, sub-screen and both depth buffers are 8-row strips in internal
// RAM, a set per core, and each finished chunk is copied out to one of
// three output frames (RGB565, 256 wide, in PSRAM on the device). Frame
// skipping is per frame: snescore_skip_render before snescore_run_frame.
//
// On the device (SNES_DEVICE_ALLOC): memory through snes_alloc_fast/slow
// (defined by the scene, src/snes/snes_scene.h); otherwise malloc.
#include <stdlib.h>
#include <string.h>

#include "snes9x.h"
#include "memmap.h"
#include "gfx.h"
#include "display.h"
#include "ppu.h"
#include "apu.h"
#include "soundux.h"
#include "cpuexec.h"
#include "spc7110.h"
#include "port_alloc.h"

#include "../snes/snescore.h"

#if defined(ESP_PLATFORM) && !defined(SNES_DEVICE_ALLOC)
#define SNES_DEVICE_ALLOC 1
#endif

#ifdef SNES_DEVICE_ALLOC
void* snes_alloc_fast(size_t n);
void* snes_alloc_slow(size_t n);
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <esp_attr.h>
#define S9X_HOT IRAM_ATTR
#else
#define S9X_HOT
#endif

// ------------------------------------------------------------- allocation

void* port_alloc_sram(size_t bytes) {
#ifdef SNES_DEVICE_ALLOC
  return snes_alloc_fast(bytes);
#else
  return malloc(bytes);
#endif
}

void* port_alloc_psram(size_t bytes) {
#ifdef SNES_DEVICE_ALLOC
  return snes_alloc_slow(bytes);
#else
  return malloc(bytes);
#endif
}

void port_alloc_free(void* p) { free(p); }

#ifdef SNES_PROFILE
uint32_t s9x_prof_render, s9x_prof_apu;
#endif

// ------------------------------------------------------------- log

#ifdef SNES_DEVICE_ALLOC
#include <stdarg.h>
void snes_log(const char* line);   // the scene's (Serial, never blocks)

int s9x_log(const char* fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  snes_log(buf);
  return n;
}
#endif

// ------------------------------------------------------------- sound lock

#ifdef SNES_DEVICE_ALLOC
static portMUX_TYPE s_snd_mux = portMUX_INITIALIZER_UNLOCKED;
void S9X_HOT port_sound_lock(void) { portENTER_CRITICAL(&s_snd_mux); }
void S9X_HOT port_sound_unlock(void) { portEXIT_CRITICAL(&s_snd_mux); }
#else
#include <pthread.h>
static pthread_mutex_t s_snd_mux = PTHREAD_MUTEX_INITIALIZER;
void port_sound_lock(void) { pthread_mutex_lock(&s_snd_mux); }
void port_sound_unlock(void) { pthread_mutex_unlock(&s_snd_mux); }
#endif

// ------------------------------------------------------------- render helper

// The other core's share of drawing a block (gfx.c, s9x_render_block):
// snescore_async_worker runs s9x_render_helper each time it is woken.
#ifdef SNES_DEVICE_ALLOC
#include <freertos/task.h>
static portMUX_TYPE s_job_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_helper;
void S9X_HOT s9x_job_lock(void) { portENTER_CRITICAL(&s_job_mux); }
void S9X_HOT s9x_job_unlock(void) { portEXIT_CRITICAL(&s_job_mux); }
bool S9X_HOT s9x_helper_wake(void) {
  if (!s_helper) return false;
  xTaskNotifyGive(s_helper);
  return true;
}
#else
#include <semaphore.h>
static pthread_mutex_t s_job_mux = PTHREAD_MUTEX_INITIALIZER;
static sem_t s_helper_sem;
static bool s_helper;
void s9x_job_lock(void) { pthread_mutex_lock(&s_job_mux); }
void s9x_job_unlock(void) { pthread_mutex_unlock(&s_job_mux); }
bool s9x_helper_wake(void) {
  if (!s_helper) return false;
  sem_post(&s_helper_sem);
  return true;
}
#endif

static bool s_async;

void* snescore_async_enable(void) {
  s_async = true;
  return &s_async;
}

// On the helper core; never returns.
void snescore_async_worker(void* handle) {
  (void)handle;
#ifdef SNES_DEVICE_ALLOC
  s_helper = xTaskGetCurrentTaskHandle();
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    s9x_render_helper();
  }
#else
  s9x_core_tls = 0;
  sem_init(&s_helper_sem, 0, 0);
  s_helper = true;
  for (;;) {
    sem_wait(&s_helper_sem);
    s9x_render_helper();
  }
#endif
}

// ------------------------------------------------------------- display

#define STRIP_GUARD_ROWS (S9X_STRIP_ROWS + 1)   // see pico-snesplus port_glue.cpp
#define NOUT 3

// Strips per core: both draw chunks of a block at once (gfx.c).
static uint8_t* strip_screen[2];
static uint8_t* strip_sub[2];
static uint8_t* strip_z[2];
static uint8_t* strip_subz[2];

int s9x_port_max_endy = SNES_HEIGHT_EXTENDED - 1;
uint8_t* s9x_port_objonline;

static uint16_t* s_out[NOUT];         // output frames, SNESCORE_W x SNESCORE_H
static int s_out_h[NOUT];
static int s_draw = -1;               // frame being drawn now, -1 if skipped
static volatile int s_ready = -1;     // newest finished frame not yet taken
static volatile int s_held = -1;      // last frame taken (the display's)
static int s_last = -1;               // newest finished frame (snescore_frame)
static bool s_skip_next;
static bool s_rendered;

void S9X_HOT s9x_port_strip_repoint(uint32_t row) {
  int c = s9x_core();
  GFX.Screen = strip_screen[c] - (size_t)row * SNES_WIDTH * 2;
  GFX.SubScreen = strip_sub[c] - (size_t)row * SNES_WIDTH * 2;
  GFX.ZBuffer = strip_z[c] - (size_t)row * SNES_WIDTH;
  GFX.SubZBuffer = strip_subz[c] - (size_t)row * SNES_WIDTH;
  // The sub-screen is addressed from the main screen by these (set once a
  // frame upstream); each core's strips are apart by their own distances
  // (on the device some may even be in PSRAM).
  GFX.Delta = (GFX.SubScreen - GFX.Screen) >> 1;
  GFX.DepthDelta = GFX.SubZBuffer - GFX.ZBuffer;
}

void S9X_HOT s9x_port_strip_copyout(uint32_t start_row, uint32_t end_row) {
  if (s_draw < 0 || end_row >= SNESCORE_H) return;
  memcpy(s_out[s_draw] + start_row * SNESCORE_W, strip_screen[s9x_core()], (end_row - start_row + 1) * SNES_WIDTH * 2);
}

// The tile writers read (never write: those pixels are masked) up to 7
// pixels left of a tile clipped at x = 0, which on a strip's first row is
// before the strip; a pad keeps that inside the allocation.
#define STRIP_PAD 16

static uint8_t* strip_alloc(size_t bytes) {
  uint8_t* p = port_alloc_sram(STRIP_PAD + bytes);
  if (!p) return NULL;
  memset(p, 0, STRIP_PAD);
  return p + STRIP_PAD;
}

bool S9xInitDisplay(void) {
  GFX.Pitch = SNES_WIDTH * 2;
  GFX.ZPitch = SNES_WIDTH;
  // hottest first (see pico-snesplus): main Z, screen, sub Z, sub-screen
  for (int c = 1; c >= 0; c--) {
    strip_z[c] = strip_alloc((size_t)STRIP_GUARD_ROWS * SNES_WIDTH);
    strip_screen[c] = strip_alloc((size_t)STRIP_GUARD_ROWS * SNES_WIDTH * 2);
    strip_subz[c] = strip_alloc((size_t)STRIP_GUARD_ROWS * SNES_WIDTH);
    strip_sub[c] = strip_alloc((size_t)STRIP_GUARD_ROWS * SNES_WIDTH * 2);
#ifndef SNES_DEVICE_ALLOC
    // host: the two sets laid out unlike each other, as they can be on the
    // device (some strips in PSRAM), so tests see the cores' sub-screen
    // distances (GFX.Delta, GFX.DepthDelta) differ
    if (c == 0 && strip_sub[c] && strip_subz[c]) {
      strip_subz[c] = strip_alloc((size_t)STRIP_GUARD_ROWS * SNES_WIDTH + 1024) + 1024;
      strip_sub[c] = strip_alloc((size_t)STRIP_GUARD_ROWS * SNES_WIDTH * 2 + 2048) + 2048;
    }
#endif
    if (!strip_z[c] || !strip_screen[c] || !strip_subz[c] || !strip_sub[c]) return false;
  }
  s9x_port_objonline = port_alloc_psram((size_t)SNES_HEIGHT_EXTENDED * 128);
  s9x_port_strip_repoint(0);
  return s9x_port_objonline != NULL;
}

void S9xDeinitDisplay(void) {}

// ------------------------------------------------------------- input

static uint32_t s_pad, s_pad2;   // controllers 1 and 2, snes9x bit layout

uint32_t S9xReadJoypad(int32_t port) { return port == 0 ? s_pad : port == 1 ? s_pad2 : 0; }
bool S9xReadMousePosition(int32_t which, int32_t* x, int32_t* y, uint32_t* buttons) {
  (void)which; (void)x; (void)y; (void)buttons;
  return false;
}
bool S9xReadSuperScopePosition(int32_t* x, int32_t* y, uint32_t* buttons) {
  (void)x; (void)y; (void)buttons;
  return false;
}
bool JustifierOffscreen(void) { return true; }
void JustifierButtons(uint32_t* b) { (void)b; }

static uint32_t pad_bits(uint16_t pad) {
  static const uint32_t map[12] = {
    SNES_B_MASK, SNES_Y_MASK, SNES_SELECT_MASK, SNES_START_MASK,
    SNES_UP_MASK, SNES_DOWN_MASK, SNES_LEFT_MASK, SNES_RIGHT_MASK,
    SNES_A_MASK, SNES_X_MASK, SNES_TL_MASK, SNES_TR_MASK,
  };
  uint32_t v = 0;
  for (int i = 0; i < 12; i++)
    if (pad & (1u << i)) v |= map[i];
  return v;
}

void snescore_set_pad(uint16_t pad) { s_pad = pad_bits(pad); }
void snescore_set_pad2(uint16_t pad) { s_pad2 = pad_bits(pad); }

// A hash of the emulated machine's state that matters to the game: the
// work RAM, the sound CPU's RAM and the CPU registers. Two devices running
// the same game on the same inputs must agree on it (SNES two-player).
uint32_t snescore_state_hash(void) {
  uint32_t h = 2166136261u;
  const uint32_t* p = (const uint32_t*)Memory.RAM;
  for (int i = 0; i < 0x20000 / 4; i++) h = (h ^ p[i]) * 16777619u;
  p = (const uint32_t*)IAPU.RAM;
  for (int i = 0; i < 0x10000 / 4; i++) h = (h ^ p[i]) * 16777619u;
  const uint8_t* r = (const uint8_t*)&ICPU.Registers;
  for (size_t i = 0; i < sizeof(ICPU.Registers); i++) h = (h ^ r[i]) * 16777619u;
  return h;
}

// ------------------------------------------------------------- core

static int s_rate = 32040;

const char* snescore_name(void) { return "snes9x"; }

void snescore_set_audio_rate(int hz) { s_rate = hz; }

bool snescore_init(void) {
  memset(&Settings, 0, sizeof(Settings));
  Settings.CyclesPercentage = 100;
  Settings.H_Max = SNES_CYCLES_PER_SCANLINE;
  Settings.HBlankStart = (256 * Settings.H_Max) / SNES_HCOUNTER_MAX;
  Settings.FrameTimePAL = 20000;
  Settings.FrameTimeNTSC = 16667;
  Settings.ControllerOption = SNES_JOYPAD;
  Settings.SoundPlaybackRate = s_rate;
  Settings.SoundInputRate = s_rate;
  Settings.SoundBufferSize = 1024;
  Settings.InterpolatedSound = false;
  Settings.APUEnabled = true;
  Settings.Shutdown = true;

  // the 64KB APU RAM first, while internal RAM is least fragmented
  if (!S9xInitAPU()) return false;
  if (!S9xInitMemory()) return false;
  if (!S9xInitSound(0, 0)) return false;
  S9xSetPlaybackRate(s_rate);
  for (int i = 0; i < NOUT; i++) {
    s_out[i] = port_alloc_psram(SNESCORE_W * SNESCORE_H * sizeof(uint16_t));
    if (!s_out[i]) return false;
    memset(s_out[i], 0, SNESCORE_W * SNESCORE_H * sizeof(uint16_t));
  }
  return true;
}

static bool load(uint8_t* rom, int len) {
  Memory.ROM = rom;
  Memory.ROM_AllocSize = len;
  Memory.ROM_Offset = 0;
  Memory.ROMReadOnly = false;
  if (!LoadROM(NULL)) return false;
  if (Settings.SDD1) return false;   // not built in
  if (!S9xInitDisplay() || !S9xInitGFX()) return false;
  S9xReset();
  if (Memory.SRAMSize) memset(Memory.SRAM, 0, (size_t)Memory.SRAMMask + 1);
  // MOMOTETSU HAPPY (SPC7110) runs its factory check program, not the game,
  // unless its cart RAM ends in this mark (written at the factory, kept by
  // the battery). A save loaded after this brings its own.
  if (Settings.SPC7110 && Memory.SRAMSize && Memory.SRAMMask + 1 >= 0x2000 &&
      strncmp(Memory.ROMName, "MOMOTETSU HAPPY", 15) == 0)
    memcpy(Memory.SRAM + 0x1ff0, "SPC7110 CHECK OK", 16);
  return true;
}

bool snescore_load_owned(uint8_t* rom, int len) { return load(rom, len); }

// Power-on again (two-player sessions start from it on both sides). The cart
// RAM is left as it is.
// A, and the low bytes of X and Y, are left as they were by S9xReset (as on
// the hardware: undefined at power-on); two devices starting a session from
// different games must agree on them too, so they start at 0.
void snescore_reset(void) {
  memset(&ICPU.Registers, 0, sizeof(ICPU.Registers));
  S9xReset();
}

void snescore_skip_render(bool skip) { s_skip_next = skip; }

// A buffer that is neither the display's nor waiting to be taken by it.
static int free_out(void) {
  int ready = s_ready, held = s_held;
  for (int i = 0; i < NOUT; i++)
    if (i != ready && i != held) return i;
  return -1;
}

void S9X_HOT snescore_run_frame(void) {
  s_draw = s_skip_next ? -1 : free_out();
  IPPU.RenderThisFrame = s_draw >= 0;
  s_rendered = s_draw >= 0;
  S9xMainLoop();
  if (s_draw >= 0) {
    int h = PPU.ScreenHeight ? PPU.ScreenHeight : SNES_HEIGHT;
    if (h < SNESCORE_H) memset(s_out[s_draw] + h * SNESCORE_W, 0, (SNESCORE_H - h) * SNESCORE_W * 2);
    s_out_h[s_draw] = h;
    s_last = s_draw;
    s_ready = s_draw;   // replaces an older frame the display didn't take
    s_draw = -1;
  }
}

bool snescore_frame_rendered(void) { return s_rendered; }
bool snescore_render_idle(void) { return free_out() >= 0; }

const uint16_t* snescore_latest_frame(int* h) {
  int r = s_ready;
  if (r < 0) return NULL;
  s_held = r;
  s_ready = -1;
  *h = s_out_h[r];
  return s_out[r];
}

int snescore_frame(uint16_t* out) {
  if (s_last < 0) {
    memset(out, 0, SNESCORE_W * SNESCORE_H * 2);
    return SNES_HEIGHT;
  }
  memcpy(out, s_out[s_last], SNESCORE_W * SNESCORE_H * 2);
  return s_out_h[s_last];
}

// ------------------------------------------------------------- audio

// Stereo at the playback rate, straight from the mixer (callable from
// another core while the emulation runs).
void snescore_samples(int16_t* out, int frames) {
  while (frames > 0) {
    int n = frames < 64 ? frames : 64;
    port_sound_lock();
    S9xMixSamples(out, n * 2);
    port_sound_unlock();
    out += n * 2;
    frames -= n;
  }
}

// Mono at the playback rate (snescore_set_audio_rate), for the device's
// audio task.
void S9X_HOT snescore_mix_mono(int16_t* out, int frames) {
  int16_t st[64 * 2];
  while (frames > 0) {
    int n = frames < 64 ? frames : 64;
    port_sound_lock();
    S9xMixSamples(st, n * 2);
    port_sound_unlock();
    for (int i = 0; i < n; i++) out[i] = (int16_t)((st[2 * i] + st[2 * i + 1]) >> 1);
    out += n;
    frames -= n;
  }
}


// ------------------------------------------------------------- the rest

uint8_t* snescore_sram(int* size) {
  if (!Memory.SRAMSize) { *size = 0; return NULL; }
  *size = (int)Memory.SRAMMask + 1;
  return Memory.SRAM;
}



int snescore_spc7110_worker(void (*kick)(void)) {
#if ENABLE_SPC7110
  if (!Settings.SPC7110) return 0;
  S9xSPC7110SetWorker(kick);
  return 1;
#else
  (void)kick;
  return 0;
#endif
}

void snescore_spc7110_work(void) {
#if ENABLE_SPC7110
  S9xSPC7110Work();
#endif
}
