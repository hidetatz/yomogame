// snescore.h backed by the yomogame SNES core (src/snes, derived from LakeSnes).
#include <stdlib.h>
#include <string.h>

#include "snescore.h"
#include "snes.h"
#include "ppu.h"

static Snes* g_snes;

const char* snescore_name(void) { return "yomo"; }

bool snescore_init(void) {
  g_snes = snes_init();
  return g_snes != NULL;
}

bool snescore_load(const uint8_t* rom, int len) { return snes_loadRom(g_snes, rom, len); }

bool snescore_load_owned(uint8_t* rom, int len) { return snes_loadRomOwned(g_snes, rom, len); }

void snescore_set_pad(uint16_t pad) {
  for (int i = 0; i < 12; i++) snes_setButtonState(g_snes, 1, i, (pad >> i) & 1);
}

// Pipelined output with async rendering (snescore_prev_frame): the frame
// just run and the one before. The worker may still be drawing the newest
// frame when the older one is fetched; if the emulation is about to draw
// into a field that still holds an unfetched frame (interlace shows the even
// field of every frame; a frame that stopped before vblank, e.g. after a
// reset, continues in the same field), the PPU first copies that frame out
// (ppu_asyncGuard). Two copy buffers alternate.
typedef struct { const uint16_t* field; int h; uint32_t seq; bool valid; uint16_t* copy; bool copied; } FrameRef;
static FrameRef g_cur, g_prev;
static uint16_t* g_copyBuf[2];
static int g_copyNext;

void snescore_run_frame(void) {
  snes_runFrame(g_snes);
  Ppu* ppu = g_snes->ppu;
  if(!ppu->async) return;
  if(g_cur.valid) g_cur.copied = ppu_asyncGuardRelease(ppu);
  g_prev = g_cur;
  g_cur.field = ppu_frame(ppu, &g_cur.h);
  g_cur.seq = ppu_asyncMarkFrame(ppu);
  g_cur.valid = true;
  g_cur.copied = false;
  uint16_t** copy = &g_copyBuf[g_copyNext];
  g_copyNext ^= 1;
  if(!*copy) *copy = SNES_ALLOC_SLOW(SNESCORE_W * SNESCORE_H * sizeof(uint16_t));
  g_cur.copy = *copy;
  ppu_asyncGuard(ppu, g_cur.field, g_cur.seq, g_cur.copy, g_cur.h);
}

const uint16_t* snescore_prev_frame_ref(int* h) {
  if(!g_prev.valid) return NULL;
  const uint16_t* src = g_prev.copy;
  if(!g_prev.copied) {
    ppu_asyncWaitFrame(g_snes->ppu, g_prev.seq);
    src = g_prev.field;
  }
  g_prev.valid = false;
  *h = g_prev.h;
  return src;
}

int snescore_prev_frame(uint16_t* out) {
  int h;
  const uint16_t* src = snescore_prev_frame_ref(&h);
  if(!src) return 0;
  memcpy(out, src, (size_t)SNESCORE_W * h * sizeof(uint16_t));
  memset(out + SNESCORE_W * h, 0, (size_t)SNESCORE_W * (SNESCORE_H - h) * sizeof(uint16_t));
  return h;
}

int snescore_frame(uint16_t* out) {
  int h;
  ppu_asyncDrain(g_snes->ppu);
  if(g_snes->ppu->async) {
    // also ends any pipelining: the frame before this one is dropped
    ppu_asyncGuardRelease(g_snes->ppu);
    g_cur.valid = g_prev.valid = false;
  }
  const uint16_t* field = ppu_frame(g_snes->ppu, &h);
  memcpy(out, field, (size_t)SNESCORE_W * h * sizeof(uint16_t));
  memset(out + SNESCORE_W * h, 0, (size_t)SNESCORE_W * (SNESCORE_H - h) * sizeof(uint16_t));
  return h;
}

void snescore_samples(int16_t* out, int frames) { snes_setSamples(g_snes, out, frames); }

uint8_t* snescore_sram(int* size) {
  *size = g_snes->cart->ramSize;
  return g_snes->cart->ram;
}

int snescore_save_state(uint8_t** out) {
  int size = snes_saveState(g_snes, NULL);
  *out = malloc(size);
  return snes_saveState(g_snes, *out);
}

bool snescore_load_state(const uint8_t* data, int len) {
  return snes_loadState(g_snes, (uint8_t*)data, len);
}

void* snescore_async_enable(void) { return ppu_asyncEnable(g_snes->ppu); }
void snescore_async_worker(void* handle) { ppu_asyncWorker((PpuAsync*) handle); }
