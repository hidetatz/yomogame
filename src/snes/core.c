// snescore.h backed by the yomogame SNES core (src/snes, derived from LakeSnes).
#include <stdlib.h>
#include <string.h>

#include "../../tools/snes/snescore.h"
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

void snescore_run_frame(void) { snes_runFrame(g_snes); }

int snescore_frame(uint16_t* out) {
  int h;
  ppu_asyncDrain(g_snes->ppu);
  const uint16_t* field = ppu_frame(g_snes->ppu, &h);
  memcpy(out, field, (size_t)SNESCORE_W * h * sizeof(uint16_t));
  memset(out + SNESCORE_W * h, 0, (size_t)SNESCORE_W * (SNESCORE_H - h) * sizeof(uint16_t));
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

void* snescore_async_enable(void) { return ppu_asyncEnable(g_snes->ppu); }
void snescore_async_worker(void* handle) { ppu_asyncWorker((PpuAsync*) handle); }
