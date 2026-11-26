// LakeSnes (tools/snes/lakesnes, unmodified) built as one unit for the
// device baseline, with per-subsystem cycle accounting wedged in by macro:
// snes.c's calls into the PPU line renderer, the APU catch-up and the DMA
// engine are redirected to wrappers that charge the cycles they take to their
// own bucket. Buckets are exclusive (nested calls, e.g. PPU lines rendered
// while a DMA runs, go to the inner one); everything else is "cpu".
#include <stdlib.h>
#include <string.h>
#include <xtensa/hal.h>

#include "lakesnes_prof.h"

uint32_t prof_acc[PROF_N];
static int prof_cur;
static uint32_t prof_t;

static inline void prof_switch(int to) {
  uint32_t now = xthal_get_ccount();
  prof_acc[prof_cur] += now - prof_t;
  prof_t = now;
  prof_cur = to;
}

void prof_begin(void) {
  prof_cur = PROF_CPU;
  prof_t = xthal_get_ccount();
}

void prof_end(void) { prof_switch(PROF_CPU); }

#include "../../tools/snes/lakesnes/cpu.c"
#include "../../tools/snes/lakesnes/spc.c"
#include "../../tools/snes/lakesnes/dsp.c"
#include "../../tools/snes/lakesnes/apu.c"
#include "../../tools/snes/lakesnes/dma.c"
#include "../../tools/snes/lakesnes/ppu.c"
#include "../../tools/snes/lakesnes/cart.c"
#include "../../tools/snes/lakesnes/input.c"
#include "../../tools/snes/lakesnes/statehandler.c"

static void prof_ppu_runLine(Ppu* ppu, int line) {
  int prev = prof_cur;
  prof_switch(PROF_PPU);
  ppu_runLine(ppu, line);
  prof_switch(prev);
}

static int prof_apu_runCycles(Apu* apu, int cycles) {
  int prev = prof_cur;
  prof_switch(PROF_APU);
  int ran = apu_runCycles(apu, cycles);
  prof_switch(prev);
  return ran;
}

static void prof_dma_handleDma(Dma* dma, int cycles) {
  int prev = prof_cur;
  prof_switch(PROF_DMA);
  dma_handleDma(dma, cycles);
  prof_switch(prev);
}

#define ppu_runLine prof_ppu_runLine
#define apu_runCycles prof_apu_runCycles
#define dma_handleDma prof_dma_handleDma
#include "../../tools/snes/lakesnes/snes.c"
#undef ppu_runLine
#undef apu_runCycles
#undef dma_handleDma

#include "../../tools/snes/lakesnes/snes_other.c"
#include "../../tools/snes/core_lakesnes.c"

// snes_loadRom copies the ROM twice (expanded copy, then cart_load's own),
// which for a 4MB game needs 12MB of PSRAM. For a headerless, power-of-two
// dump (every ROM used here) take ownership of the caller's buffer instead;
// anything else falls back to the copying loader. `rom` is consumed either way.
static bool load_copy(uint8_t* rom, int len) {
  bool ok = snescore_load(rom, len);
  free(rom);
  return ok;
}

bool bench_load_rom(uint8_t* rom, int len) {
  if (len < 0x8000 || (len & (len - 1))) return load_copy(rom, len);
  CartHeader headers[4];
  memset(headers, 0, sizeof(headers));
  for (int i = 0; i < 4; i++) headers[i].score = -50;
  readHeader(rom, len, 0x7fc0, &headers[0]);                    // LoROM
  if (len >= 0x10000) readHeader(rom, len, 0xffc0, &headers[2]); // HiROM
  int used = headers[2].score > headers[0].score ? 2 : 0;
  if (headers[used].cartType == 0 || headers[used].cartType > 3) return load_copy(rom, len);

  Cart* cart = g_snes->cart;
  free(cart->rom);
  free(cart->ram);
  int ram = headers[used].chips > 0 ? headers[used].ramSize : 0;
  cart->type = headers[used].cartType;
  cart->rom = rom;
  cart->romSize = len;
  cart->ram = ram ? calloc(1, ram) : NULL;
  cart->ramSize = ram;
  snes_reset(g_snes, true);
  g_snes->palTiming = headers[used].pal;
  return true;
}
