
#ifndef SNES_H
#define SNES_H

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

#include "snes_alloc.h"

typedef struct Snes Snes;
typedef struct SnesApuAsync SnesApuAsync;

// samples per frame the async APU hands out (32040Hz / 60, as the frontends)
#define SNES_SAMPLES_PER_FRAME 534

#include "cpu.h"
#include "apu.h"
#include "dma.h"
#include "ppu.h"
#include "cart.h"
#include "input.h"
#include "statehandler.h"

struct Snes {
  Cpu* cpu;
  Apu* apu;
  Ppu* ppu;
  Dma* dma;
  Cart* cart;
  bool palTiming;
  // input
  Input* input1;
  Input* input2;
  // ram
  uint32_t ramAdr;
  // frame timing
  uint16_t hPos;
  uint16_t vPos;
  uint32_t frames;
  uint64_t lineBase; // master cycle count at hPos 0 of this line (snes_now)
  uint64_t syncCycle;
  // apu catch-up: owed APU cycles, in 1/apuDen units, accounted up to
  // apuLastCycle (LakeSnes kept a double it added to every 2 master cycles)
  int64_t apuCatchup;
  uint64_t apuLastCycle;
  // snes_runCycles: steps at hPos below this are plain (no event, IRQ edge
  // detector settled), 0 = unknown. Not saved; cleared by anything that
  // could move it (a full step, IRQ register writes, reset, state load).
  uint16_t plainLimit;
  // non-NULL: the APU runs on another thread (snes_apuAsyncEnable)
  SnesApuAsync* apuAsync;
  // nmi / irq
  bool hIrqEnabled;
  bool vIrqEnabled;
  bool nmiEnabled;
  uint16_t hTimer;
  uint16_t vTimer;
  bool inNmi;
  bool irqCondition;
  bool inIrq;
  bool inVblank;
  // joypad handling
  uint16_t portAutoRead[4]; // as read by auto-joypad read
  bool autoJoyRead;
  uint64_t autoJoyEnd; // snes_now() when auto-joypad reading is done (LakeSnes' autoJoyTimer = end - now)
  bool ppuLatch;
  // multiplication/division
  uint8_t multiplyA;
  uint16_t multiplyResult;
  uint16_t divideA;
  uint16_t divideResult;
  // misc
  bool fastMem;
  uint8_t openBus;
  // fast memory map (snes_buildMemMap): per 32KB half-bank (24-bit address
  // >> 15), a pointer to its ROM if every address in it reads plain ROM,
  // else NULL. WRAM is recognized directly; everything else takes the full
  // snes_read path.
  uint8_t** romMap;   // [512], allocated apart: WRAM + ARAM just fit the device's largest block
  // big arrays last: keeps the hot fields above at small offsets (cheap loads)
  uint8_t ram[0x20000];
};

Snes* snes_init(void);
void snes_free(Snes* snes);
void snes_reset(Snes* snes, bool hard);
void snes_buildMemMap(Snes* snes);

// Async APU: the APU is run by whoever calls snes_apuAsyncStep (another
// core), from commands the emulation posts at exactly the points it would
// have caught the APU up itself (frame end, port writes, port reads - only
// the last wait for it), with the master-cycle time; the catch-up arithmetic
// moves along, so the APU runs the same cycles as before. Each frame's
// samples (SNES_SAMPLES_PER_FRAME, stereo) come out of a small queue.
void snes_apuAsyncEnable(Snes* snes);
bool snes_apuAsyncStep(Snes* snes);   // runs pending commands; true if there were any
bool snes_apuAsyncSamples(Snes* snes, int16_t* out, bool wait);   // the next frame's samples
void snes_apuAsyncDrain(Snes* snes);
// Master cycles since reset. (A line's cycles all advance hPos, so the
// count is the line's start plus hPos; plain steps then only touch hPos.)
static inline uint64_t snes_now(const Snes* snes) { return snes->lineBase + snes->hPos; }
void snes_handleState(Snes* snes, StateHandler* sh);
void snes_runFrame(Snes* snes);
// used by dma, cpu
void snes_runCycles(Snes* snes, int cycles);
void snes_syncCycles(Snes* snes, bool start, int syncCycles);
uint8_t snes_readBBus(Snes* snes, uint8_t adr);
void snes_writeBBus(Snes* snes, uint8_t adr, uint8_t val);
uint8_t snes_read(Snes* snes, uint32_t adr);
void snes_write(Snes* snes, uint32_t adr, uint8_t val);
void snes_cpuIdle(void* mem, bool waiting);
uint8_t snes_cpuRead(void* mem, uint32_t adr);
void snes_cpuWrite(void* mem, uint32_t adr, uint8_t val);
// debugging
void snes_runCpuCycle(Snes* snes);
void snes_runSpcCycle(Snes* snes);

// snes_other.c functions:

bool snes_loadRom(Snes* snes, const uint8_t* data, int length);
// As snes_loadRom, but takes ownership of `data` (from SNES_ALLOC_SLOW) and
// works on it in place (a 4MB game would otherwise need 12MB): the copier
// header is dropped and the size mirrored up to a power of two in that
// buffer, which then becomes the cart ROM. Freed on failure.
bool snes_loadRomOwned(Snes* snes, uint8_t* data, int length);
void snes_setButtonState(Snes* snes, int player, int button, bool pressed);
void snes_setSamples(Snes* snes, int16_t* sampleData, int samplesPerFrame);
int snes_saveBattery(Snes* snes, uint8_t* data);
bool snes_loadBattery(Snes* snes, uint8_t* data, int size);
int snes_saveState(Snes* snes, uint8_t* data);
bool snes_loadState(Snes* snes, uint8_t* data, int size);

#endif
