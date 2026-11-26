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
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// one translation unit: lets SNES_INLINE (snes_alloc.h) force the bus path inline
#define SNES_UNITY 1

// The opcode switches (cpu.c, spc.c) as jump tables, not compare trees:
// ESP-IDF builds without them by default (tables live in flash, unusable
// from IRAM while the cache is off), which only matters for ISRs.
#pragma GCC optimize("jump-tables")

#include "core_prof.h"

uint32_t prof_acc[SNES_PROF_N];   // emulation core, per frame (reset by the caller)
uint64_t prof_acc0[SNES_PROF_N];  // render worker core, cumulative
uint32_t snes_prof_count[SNES_CNT_N];
static int prof_core;              // the core the emulation runs on
static int prof_cur[2];
static uint32_t prof_t[2];

static inline void prof_switch(int core, int to) {
  uint32_t now = xthal_get_ccount();
  uint32_t dt = now - prof_t[core];
  if(core == prof_core) prof_acc[prof_cur[core]] += dt;
  else prof_acc0[prof_cur[core]] += dt;
  prof_t[core] = now;
  prof_cur[core] = to;
}

int snes_prof_enter(int bucket) {
  int core = xPortGetCoreID();
  int prev = prof_cur[core];
  prof_switch(core, bucket);
  return prev;
}

void snes_prof_leave(int prev) { prof_switch(xPortGetCoreID(), prev); }

void prof_begin(void) {
  prof_core = xPortGetCoreID();
  prof_cur[prof_core] = SNES_PROF_CPU;
  prof_t[prof_core] = xthal_get_ccount();
}

void prof_end(void) { prof_switch(prof_core, SNES_PROF_CPU); }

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
// emulated state is disturbed; nothing is checked afterwards). Before each
// call hPos is put back inside a plain run (600, next event at 1104), so no
// PPU line, IRQ or APU work is included. Cycles per call, loop overhead
// (including the hPos store) subtracted.
void bench_micro(void (*print)(const char* name, double cycles)) {
  const int n = 20000;
  Snes* snes = g_snes;
  volatile uint32_t sink = 0;
  snes->dma->hdmaInitRequested = snes->dma->hdmaRunRequested = false;
  snes->dma->dmaState = 0;
  uint32_t t0 = xthal_get_ccount();
  for(int i = 0; i < n; i++) { snes->hPos = 600; sink += i; }
  uint32_t base = xthal_get_ccount() - t0;
#define MICRO(name, body) do { \
    snes->plainLimit = 0; \
    t0 = xthal_get_ccount(); \
    for(int i = 0; i < n; i++) { snes->hPos = 600; body; } \
    print(name, (double)(xthal_get_ccount() - t0 - base) / n); \
  } while(0)
  MICRO("runCycles(8) plain", snes_runCycles(snes, 8));
  MICRO("cpuRead WRAM", sink += snes_cpuRead(snes, 0x7e0000 | (i & 0xffff)));
  MICRO("cpuRead ROM", sink += snes_cpuRead(snes, 0x808000 | (i & 0x7fff)));
  MICRO("cpuWrite WRAM", snes_cpuWrite(snes, 0x7e0000 | (i & 0xffff), i));
  MICRO("cpuIdle", snes_cpuIdle(snes, false));
  MICRO("rread WRAM (no timing)", sink += snes_rread(snes, 0x7e0000 | (i & 0xffff)));
  // NOPs from WRAM (EA = read opcode + idle)
  memset(snes->ram, 0xea, 0x10000);
  Cpu* cpu = snes->cpu;
  cpu->k = 0x7e;
  cpu->waiting = cpu->stopped = cpu->resetWanted = false;
  cpu->intWanted = cpu->irqWanted = cpu->nmiWanted = false;
  MICRO("cpu_runOpcode NOP", { cpu->pc = 0x1000; cpu_runOpcode(cpu); });
  // LDA $1000 (AD 00 10): opcode + 2 operand reads + data read
  for(int a = 0; a < 0x10000; a += 3) { snes->ram[a] = 0xad; snes->ram[a + 1] = 0x00; snes->ram[a + 2] = 0x10; }
  cpu->db = 0x7e;
  MICRO("cpu_runOpcode LDA abs", { cpu->pc = 0x1002 - 0x1002 % 3; cpu_runOpcode(cpu); });
#undef MICRO
  (void)sink;
}
