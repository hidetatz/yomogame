// snescore.h backed by the LakeSnes reference (tools/snes/lakesnes, MIT).
#include <stdlib.h>
#include <string.h>

#include "../../src/snes/snescore.h"
#include "lakesnes/snes.h"
#include "lakesnes/ppu.h"

static Snes* g_snes;
static uint8_t* g_rgbx;   // 512 x 480 x 4, LakeSnes' native output

const char* snescore_name(void) { return "lakesnes"; }

bool snescore_init(void) {
  g_snes = snes_init();
  g_rgbx = malloc(512 * 480 * 4);
  if (!g_snes || !g_rgbx) return false;
  snes_setPixelFormat(g_snes, pixelFormatXRGB);   // bytes: B, G, R, X
  return true;
}

bool snescore_load(const uint8_t* rom, int len) { return snes_loadRom(g_snes, rom, len); }

bool snescore_load_owned(uint8_t* rom, int len) {
  bool ok = snes_loadRom(g_snes, rom, len);
  free(rom);
  return ok;
}

void snescore_set_pad(uint16_t pad) {
  for (int i = 0; i < 12; i++) snes_setButtonState(g_snes, 1, i, (pad >> i) & 1);
}

void snescore_run_frame(void) { snes_runFrame(g_snes); }

int snescore_frame(uint16_t* out) {
  snes_setPixels(g_snes, g_rgbx);
  bool overscan = g_snes->ppu->frameOverscan;
  int h = overscan ? 239 : 224;
  int top = overscan ? 2 : 16;   // first output row ppu_putPixels writes
  memset(out, 0, SNESCORE_W * SNESCORE_H * sizeof(uint16_t));
  for (int y = 0; y < h; y++) {
    // even line of the doubled pair; pixel 1 of each pair is the main screen
    const uint8_t* src = g_rgbx + (size_t)(top + y * 2) * 2048;
    for (int x = 0; x < SNESCORE_W; x++) {
      const uint8_t* p = src + x * 8 + 4;
      out[y * SNESCORE_W + x] = (uint16_t)(((p[2] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[0] >> 3));
    }
  }
  return h;
}

void snescore_samples(int16_t* out, int frames) { snes_setSamples(g_snes, out, frames); }

int snescore_save_state(uint8_t** out) {
  int size = snes_saveState(g_snes, NULL);
  *out = malloc(size);
  return snes_saveState(g_snes, *out);
}

bool snescore_load_state(const uint8_t* data, int len) {
  return snes_loadState(g_snes, (uint8_t*)data, len);
}

void* snescore_async_enable(void) { return NULL; }
void snescore_async_worker(void* handle) { (void) handle; }
int snescore_prev_frame(uint16_t* out) { (void) out; return 0; }
const uint16_t* snescore_prev_frame_ref(int* h) { (void) h; return NULL; }
uint8_t* snescore_sram(int* size) { *size = g_snes->cart->ramSize; return g_snes->cart->ram; }
void snescore_skip_render(bool skip) { (void) skip; }
bool snescore_render_idle(void) { return true; }
bool snescore_frame_rendered(void) { return true; }
const uint16_t* snescore_prev_frame_ready(int* h) { (void) h; return NULL; }
bool snescore_samples_ready(int16_t* out) { snes_setSamples(g_snes, out, 534); return true; }
const uint16_t* snescore_latest_frame(int* h) { (void) h; return NULL; }
