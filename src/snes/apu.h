
#ifndef APU_H
#define APU_H

#include <stdint.h>
#include <stdbool.h>

typedef struct Apu Apu;

#include "snes.h"
#include "spc.h"
#include "dsp.h"
#include "statehandler.h"

typedef struct Timer {
  uint8_t cycles;
  uint8_t divider;
  uint8_t target;
  uint8_t counter;
  bool enabled;
} Timer;

struct Apu {
  Snes* snes;
  Spc* spc;
  Dsp* dsp;
  bool romReadable;
  uint8_t dspAdr;
  uint32_t cycles;
  uint32_t timerCycles; // apu->cycles the timers are accounted up to (apu_catchupTimers)
  uint8_t inPorts[6]; // includes 2 bytes of ram
  uint8_t outPorts[4];
  Timer timer[3];
  // ARAM, allocated apart (SNES_ALLOC_FAST): on the device it has to share the
  // largest internal block with WRAM, and smaller pieces pack better
  uint8_t* ram;
};

Apu* apu_init(Snes* snes);
void apu_free(Apu* apu);
void apu_reset(Apu* apu);
void apu_handleState(Apu* apu, StateHandler* sh);
int apu_runCycles(Apu* apu, int wantedCycles);
uint8_t apu_read(Apu* apu, uint16_t adr);
void apu_write(Apu* apu, uint16_t adr, uint8_t val);
uint8_t apu_spcRead(void* mem, uint16_t adr);
void apu_spcWrite(void* mem, uint16_t adr, uint8_t val);
void apu_spcIdle(void* mem, bool waiting);

#endif
