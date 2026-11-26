// The yomogame SNES core (src/snes) built as one unit for the device
// benchmark, with per-subsystem cycle accounting: snes.c's calls into the PPU
// line renderer, the APU catch-up and the DMA engine are redirected by macro
// to wrappers that charge their cycles to their own bucket, and the PPU's own
// SNES_PROF_IN/OUT hooks (src/snes/snes_prof.h, on with SNES_PROFILE) split
// the PPU further. Buckets are exclusive (nested calls go to the inner one);
// everything else is "cpu".
#include <stdlib.h>
#include <string.h>
#include <xtensa/hal.h>

#include "core_prof.h"

uint32_t prof_acc[SNES_PROF_N];
uint32_t snes_prof_count[SNES_CNT_N];
static int prof_cur;
static uint32_t prof_t;

static inline void prof_switch(int to) {
  uint32_t now = xthal_get_ccount();
  prof_acc[prof_cur] += now - prof_t;
  prof_t = now;
  prof_cur = to;
}

int snes_prof_enter(int bucket) {
  int prev = prof_cur;
  prof_switch(bucket);
  return prev;
}

void snes_prof_leave(int prev) { prof_switch(prev); }

void prof_begin(void) {
  prof_cur = SNES_PROF_CPU;
  prof_t = xthal_get_ccount();
}

void prof_end(void) { prof_switch(SNES_PROF_CPU); }

#include "../snes/cpu.c"
#include "../snes/spc.c"
#include "../snes/dsp.c"
#include "../snes/apu.c"
#include "../snes/dma.c"
#include "../snes/ppu.c"
#include "../snes/cart.c"
#include "../snes/input.c"
#include "../snes/statehandler.c"

static void prof_ppu_runLine(Ppu* ppu, int line) {
  int prev = snes_prof_enter(SNES_PROF_PPU);
  ppu_runLine(ppu, line);
  snes_prof_leave(prev);
}

static int prof_apu_runCycles(Apu* apu, int cycles) {
  int prev = snes_prof_enter(SNES_PROF_APU);
  int ran = apu_runCycles(apu, cycles);
  snes_prof_leave(prev);
  return ran;
}

static void prof_dma_handleDma(Dma* dma, int cycles) {
  int prev = snes_prof_enter(SNES_PROF_DMA);
  dma_handleDma(dma, cycles);
  snes_prof_leave(prev);
}

#define ppu_runLine prof_ppu_runLine
#define apu_runCycles prof_apu_runCycles
#define dma_handleDma prof_dma_handleDma
#include "../snes/snes.c"
#undef ppu_runLine
#undef apu_runCycles
#undef dma_handleDma

#include "../snes/snes_other.c"
#include "../snes/core.c"

// Micro-benchmarks of the CPU-side bus paths, run after the windows (the
// emulated state is disturbed; nothing is checked afterwards). Cycles per
// call, empty-loop overhead subtracted.
void bench_micro(void (*print)(const char* name, double cycles)) {
  const int n = 100000;
  volatile uint32_t sink = 0;
  uint32_t t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) sink += i;
  uint32_t base = xthal_get_ccount() - t0;

  t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) sink += snes_cpuRead(g_snes, 0x7e0000 | (i & 0xffff));
  print("cpuRead WRAM", (double)(xthal_get_ccount() - t0 - base) / n);

  t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) sink += snes_cpuRead(g_snes, 0x808000 | (i & 0x7fff));
  print("cpuRead ROM", (double)(xthal_get_ccount() - t0 - base) / n);

  t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) snes_cpuWrite(g_snes, 0x7e0000 | (i & 0xffff), i);
  print("cpuWrite WRAM", (double)(xthal_get_ccount() - t0 - base) / n);

  t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) sink += snes_rread(g_snes, 0x7e0000 | (i & 0xffff));
  print("rread WRAM (no timing)", (double)(xthal_get_ccount() - t0 - base) / n);

  t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) snes_runCycles(g_snes, 8);
  print("runCycles(8) incl. events", (double)(xthal_get_ccount() - t0 - base) / n);

  int ops = 0;
  t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) { cpu_runOpcode(g_snes->cpu); ops++; }
  print("cpu_runOpcode incl. everything", (double)(xthal_get_ccount() - t0 - base) / n);
  (void)sink;
}
