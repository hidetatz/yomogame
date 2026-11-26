
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>

#include "snes.h"
#include "snes_alloc.h"
#include "snes_prof.h"
#include "cpu.h"
#include "apu.h"
#include "spc.h"
#include "dma.h"
#include "ppu.h"
#include "cart.h"
#include "input.h"
#include "statehandler.h"

// APU cycles per master cycle, as an exact fraction: 32040 * 32 / (1364 * 262 * 60)
// (NTSC) or / (1364 * 312 * 50) (PAL).
#define APU_NUM 1025280LL
#define APU_DEN_NTSC 21442080LL
#define APU_DEN_PAL 21278400LL
static inline int64_t apuDen(Snes* snes) { return snes->palTiming ? APU_DEN_PAL : APU_DEN_NTSC; }

static void snes_runCycle(Snes* snes);
enum { APU_CMD_CATCHUP = 0, APU_CMD_WRITE = 1, APU_CMD_FRAME = 2 };   // async APU commands
static void snes_catchupApu(Snes* snes);
static uint32_t snes_apuPost(Snes* snes, uint32_t type, uint32_t arg);
static void snes_apuWait(Snes* snes, uint32_t seq);
static void snes_doAutoJoypad(Snes* snes);
static uint8_t snes_readReg(Snes* snes, uint16_t adr);
static void snes_writeReg(Snes* snes, uint16_t adr, uint8_t val);
static uint8_t snes_rread(Snes* snes, uint32_t adr); // wrapped by read, to set open bus
static inline int snes_getAccessTime(Snes* snes, uint32_t adr);

Snes* snes_init(void) {
  Snes* snes = SNES_ALLOC_FAST(sizeof(Snes));
  snes->apuAsync = NULL;
  snes->romMap = SNES_ALLOC_FAST(512 * sizeof(uint8_t*));
  snes->cpu = cpu_init(snes, snes_cpuRead, snes_cpuWrite, snes_cpuIdle);
  snes->apu = apu_init(snes);
  snes->dma = dma_init(snes);
  snes->ppu = ppu_init(snes);
  snes->cart = cart_init(snes);
  snes->input1 = input_init(snes);
  snes->input2 = input_init(snes);
  snes->palTiming = false;
  return snes;
}

void snes_free(Snes* snes) {
  cpu_free(snes->cpu);
  apu_free(snes->apu);
  dma_free(snes->dma);
  ppu_free(snes->ppu);
  cart_free(snes->cart);
  input_free(snes->input1);
  input_free(snes->input2);
  free(snes->romMap);
  free(snes);
}

void snes_reset(Snes* snes, bool hard) {
  snes_apuAsyncDrain(snes);   // the APU thread owns the APU until then
  cpu_reset(snes->cpu, hard);
  apu_reset(snes->apu);
  dma_reset(snes->dma);
  ppu_reset(snes->ppu);
  input_reset(snes->input1);
  input_reset(snes->input2);
  cart_reset(snes->cart);
  if(hard) memset(snes->ram, 0, sizeof(snes->ram));
  snes->ramAdr = 0;
  snes->hPos = 0;
  snes->vPos = 0;
  snes->frames = 0;
  snes->lineBase = 0;
  snes->syncCycle = 0;
  snes->apuCatchup = 0;
  snes->apuLastCycle = 0;
  snes->plainLimit = 0;
  snes->hIrqEnabled = false;
  snes->vIrqEnabled = false;
  snes->nmiEnabled = false;
  snes->hTimer = 0x1ff;
  snes->vTimer = 0x1ff;
  snes->inNmi = false;
  snes->irqCondition = false;
  snes->inIrq = false;
  snes->inVblank = false;
  memset(snes->portAutoRead, 0, sizeof(snes->portAutoRead));
  snes->autoJoyRead = false;
  snes->autoJoyEnd = 0;
  snes->ppuLatch = false;
  snes->multiplyA = 0xff;
  snes->multiplyResult = 0xfe01;
  snes->divideA = 0xffff;
  snes->divideResult = 0x101;
  snes->fastMem = false;
  snes->openBus = 0;
  snes_buildMemMap(snes);
}

void snes_buildMemMap(Snes* snes) {
  for(int half = 0; half < 512; half++) {
    int bank = half >> 1;
    bool system = bank < 0x40 || (bank >= 0x80 && bank < 0xc0);
    uint16_t adr = (half & 1) ? 0x8000 : 0;
    // WRAM banks and the system banks' lower halves (WRAM, I/O) never map here
    bool rom = !(bank == 0x7e || bank == 0x7f) && !(system && adr == 0);
    snes->romMap[half] = rom ? cart_romPtr(snes->cart, bank, adr) : NULL;
  }
}

void snes_handleState(Snes* snes, StateHandler* sh) {
  snes_apuAsyncDrain(snes);   // the APU thread owns the APU until then
  // LakeSnes' autoJoyTimer: master cycles left of the auto-joypad read
  uint64_t nowCycles = snes_now(snes);
  uint16_t autoJoyTimer = snes->autoJoyEnd > nowCycles ? (uint16_t) (snes->autoJoyEnd - nowCycles) : 0;
  sh_handleBools(sh,
    &snes->palTiming, &snes->hIrqEnabled, &snes->vIrqEnabled, &snes->nmiEnabled, &snes->inNmi, &snes->irqCondition,
    &snes->inIrq, &snes->inVblank, &snes->autoJoyRead, &snes->ppuLatch, &snes->fastMem, NULL
  );
  sh_handleBytes(sh, &snes->multiplyA, &snes->openBus, NULL);
  sh_handleWords(sh,
    &snes->hPos, &snes->vPos, &snes->hTimer, &snes->vTimer,
    &snes->portAutoRead[0], &snes->portAutoRead[1], &snes->portAutoRead[2], &snes->portAutoRead[3],
    &autoJoyTimer, &snes->multiplyResult, &snes->divideA, &snes->divideResult, NULL
  );
  sh_handleInts(sh, &snes->ramAdr, &snes->frames, NULL);
  uint64_t cycles = snes_now(snes);
  sh_handleLongLongs(sh, &cycles, &snes->syncCycle, NULL);
  if(!sh->saving) {
    // hPos is loaded above
    snes->lineBase = cycles - snes->hPos;
    snes->autoJoyEnd = cycles + autoJoyTimer;
  }
  // stored as LakeSnes' double (owed APU cycles), for state compatibility
  double apuCatchupCycles = 0;
  if(sh->saving) {
    int64_t owed = snes->apuCatchup + (int64_t) (snes_now(snes) - snes->apuLastCycle) * APU_NUM;
    apuCatchupCycles = (double) owed / (double) apuDen(snes);
  }
  sh_handleDoubles(sh, &apuCatchupCycles, NULL);
  if(!sh->saving) {
    snes->apuCatchup = llround(apuCatchupCycles * (double) apuDen(snes));
    snes->apuLastCycle = snes_now(snes);
    snes->plainLimit = 0;
  }
  sh_handleByteArray(sh, snes->ram, 0x20000);
  // components
  cpu_handleState(snes->cpu, sh);
  dma_handleState(snes->dma, sh);
  ppu_handleState(snes->ppu, sh);
  apu_handleState(snes->apu, sh);
  input_handleState(snes->input1, sh);
  input_handleState(snes->input2, sh);
  cart_handleState(snes->cart, sh);
}

SNES_HOT void snes_runFrame(Snes* snes) {
  // TODO: improve handling of dma's that take up entire vblank / frame
  // Run until we are starting a new frame (leaving vblank), then until we
  // are at vblank, or we end up at next frame (DMA caused vblank to be
  // skipped). One loop with one call site, so the opcode interpreter can be
  // inlined here once (SNES_INLINE: fewer call levels, see snes_alloc.h).
  bool started = false;
  uint32_t frame = 0;
  for(;;) {
    if(!started && !snes->inVblank) {
      started = true;
      frame = snes->frames;
    }
    if(started && (snes->inVblank || frame != snes->frames)) break;
    cpu_runOpcode(snes->cpu);
  }
  // catch up the apu after running (and hand out the frame's samples)
  if(snes->apuAsync) snes_apuPost(snes, APU_CMD_FRAME, 0);
  else snes_catchupApu(snes);
}

// IRQ condition at an hPos where the h-timer doesn't match (constant over a
// line, since nothing but hPos changes while cycles run).
static inline bool snes_irqConditionElsewhere(Snes* snes) {
  return (snes->vIrqEnabled || snes->hIrqEnabled) &&
    (snes->vPos == snes->vTimer || !snes->vIrqEnabled) && !snes->hIrqEnabled;
}

// The hPos of the last 2-cycle step of the current line.
static inline int snes_lastStepPos(Snes* snes) {
  if(!snes->palTiming) {
    return (snes->vPos == 240 && !snes->ppu->evenFrame && !snes->ppu->frameInterlace) ? 1358 : 1362;
  }
  return (snes->vPos == 311 && !snes->ppu->evenFrame && snes->ppu->frameInterlace) ? 1366 : 1362;
}

// Advances `steps` 2-cycle steps known to be plain.
static inline void snes_plainSteps(Snes* snes, int steps) {
  snes->hPos += 2 * steps;
}

SNES_HOT static void snes_runCyclesSlow(Snes* snes, int cycles);

// The common case inline: the whole run lies in the known plain run.
static SNES_INLINE void snes_runCyclesFast(Snes* snes, int cycles) {
  if(snes->hPos + cycles >= 536 && snes->hPos < 536) {
    // if we go past 536, add 40 cycles for dram refersh
    cycles += 40;
  }
  if(snes->hPos + cycles <= snes->plainLimit) {
    snes_plainSteps(snes, cycles / 2);
    return;
  }
  snes_runCyclesSlow(snes, cycles);
}

void snes_runCycles(Snes* snes, int cycles) {
  snes_runCyclesFast(snes, cycles);
}

// cycles already include the DRAM refresh
SNES_HOT static void snes_runCyclesSlow(Snes* snes, int cycles) {
  // snes_runCycle does something only at a few hPos values; between them a
  // run of steps just advances the clocks, so take those in one go. The IRQ
  // edge detector is kept exact: a run is only skipped through when its
  // condition equals the one already latched.
  int i = 0;
  while(i < cycles) {
    int h = snes->hPos;
    // next hPos where the step isn't plain (h itself if it isn't)
    int next = snes_lastStepPos(snes);
    if(h <= 16) next = 16;
    else if(h <= 512) next = 512;
    else if(h <= 1104 && 1104 < next) next = 1104;
    if(snes->hIrqEnabled) {
      int ht = snes->hTimer * 4;
      if(ht >= h && ht < next) next = ht;
    }
    int steps = 0;
    if(h != 0 && next > h && snes->irqCondition == snes_irqConditionElsewhere(snes)) {
      snes->plainLimit = next;
      steps = (next - h) / 2;
      int left = (cycles - i + 1) / 2;
      if(steps > left) steps = left;
    }
    if(steps <= 0) {
      snes_runCycle(snes);
      i += 2;
      continue;
    }
    snes_plainSteps(snes, steps);
    i += 2 * steps;
  }
}

void snes_syncCycles(Snes* snes, bool start, int syncCycles) {
  if(start) {
    snes->syncCycle = snes_now(snes);
    int count = syncCycles - (snes->syncCycle % syncCycles);
    snes_runCycles(snes, count);
  } else {
    int count = syncCycles - ((snes_now(snes) - snes->syncCycle) % syncCycles);
    snes_runCycles(snes, count);
  }
}

SNES_HOT static void snes_runCycle(Snes* snes) {
  SNES_PROF_COUNT(SNES_CNT_FULLSTEP);
  snes->plainLimit = 0;
  // check for h/v timer irq's
  bool condition = (
    (snes->vIrqEnabled || snes->hIrqEnabled) &&
    (snes->vPos == snes->vTimer || !snes->vIrqEnabled) &&
    (snes->hPos == snes->hTimer * 4 || !snes->hIrqEnabled)
  );
  if(!snes->irqCondition && condition) {
    snes->inIrq = true;
    cpu_setIrq(snes->cpu, true);
  }
  snes->irqCondition = condition;
  // handle positional stuff
  if(snes->hPos == 0) {
    // Async APU: keep it running alongside, every 8 lines, so little is left
    // to wait for at a port read or frame end. (Extra catch-up points don't
    // change anything: the APU stops at the first opcode boundary past the
    // cumulative target either way, and only meets the CPU at the ports.)
    if(snes->apuAsync && (snes->vPos & 7) == 0) snes_apuPost(snes, APU_CMD_CATCHUP, 0);
    // end of hblank, do most vPos-tests
    bool startingVblank = false;
    if(snes->vPos == 0) {
      // end of vblank
      snes->inVblank = false;
      snes->inNmi = false;
      ppu_handleFrameStart(snes->ppu);
    } else if(snes->vPos == 225) {
      // ask the ppu if we start vblank now or at vPos 240 (overscan)
      startingVblank = !ppu_checkOverscan(snes->ppu);
    } else if(snes->vPos == 240){
      // if we are not yet in vblank, we had an overscan frame, set startingVblank
      if(!snes->inVblank) startingVblank = true;
    }
    if(startingVblank) {
      // if we are starting vblank
      ppu_handleVblank(snes->ppu);
      snes->inVblank = true;
      snes->inNmi = true;
      if(snes->autoJoyRead) {
        // TODO: this starts a little after start of vblank
        snes->autoJoyEnd = snes_now(snes) + 4224; // as the timer, counted from this step
        snes_doAutoJoypad(snes);
      }
      if(snes->nmiEnabled) {
        cpu_nmi(snes->cpu);
      }
    }
  } else if(snes->hPos == 16) {
    if(snes->vPos == 0) snes->dma->hdmaInitRequested = true;
  } else if(snes->hPos == 512) {
    // render the line halfway of the screen for better compatibility
    if(!snes->inVblank && snes->vPos > 0) ppu_runLine(snes->ppu, snes->vPos);
  } else if(snes->hPos == 1104) {
    if(!snes->inVblank) snes->dma->hdmaRunRequested = true;
  }
  // handle autoJoyRead-timer
  // increment position
  snes->hPos += 2;
  if(!snes->palTiming) {
    // line 240 of odd frame with no interlace is 4 cycles shorter
    if((snes->hPos == 1360 && snes->vPos == 240 && !snes->ppu->evenFrame && !snes->ppu->frameInterlace) || snes->hPos == 1364) {
      snes->lineBase += snes->hPos;
      snes->hPos = 0;
      snes->vPos++;
      // even interlace frame is 263 lines
      if((snes->vPos == 262 && (!snes->ppu->frameInterlace || !snes->ppu->evenFrame)) || snes->vPos == 263) {
        snes->vPos = 0;
        snes->frames++;
      }
    }
  } else {
    // line 311 of odd frame with interlace is 4 cycles longer
    if((snes->hPos == 1364 && (snes->vPos != 311 || snes->ppu->evenFrame || !snes->ppu->frameInterlace)) || snes->hPos == 1368) {
      snes->lineBase += snes->hPos;
      snes->hPos = 0;
      snes->vPos++;
      // even interlace frame is 313 lines
      if((snes->vPos == 312 && (!snes->ppu->frameInterlace || !snes->ppu->evenFrame)) || snes->vPos == 313) {
        snes->vPos = 0;
        snes->frames++;
      }
    }
  }
}

// Runs the APU up to master cycle `now` (whole SPC opcodes; the overshoot
// is carried in apuCatchup).
SNES_HOT static void snes_apuRunTo(Snes* snes, uint64_t now) {
  int64_t den = apuDen(snes);
  snes->apuCatchup += (int64_t) (now - snes->apuLastCycle) * APU_NUM;
  snes->apuLastCycle = now;
  int catchupCycles = (int) (snes->apuCatchup / den);
  int ranCycles = apu_runCycles(snes->apu, catchupCycles);
  snes->apuCatchup -= (int64_t) ranCycles * den;
}

SNES_HOT static void snes_catchupApu(Snes* snes) {
  snes_apuRunTo(snes, snes_now(snes));
}

// ---------------------------------------------------------------------------
// Async APU (snes_apuAsyncEnable). One producer (the emulation) posts
// commands, one consumer (snes_apuAsyncStep) runs them in order.
// ---------------------------------------------------------------------------

typedef struct { uint64_t when; uint32_t type; uint32_t arg; } ApuCmd;
#define APU_CMDS 256   // power of two
#define APU_FIFO 8     // frames of samples

struct SnesApuAsync {
  ApuCmd cmd[APU_CMDS];
  uint32_t head;       // posted (producer)
  uint32_t done;       // completed (consumer)
  int16_t* fifo;       // APU_FIFO frames x SNES_SAMPLES_PER_FRAME stereo
  uint32_t fifoHead;   // frames produced (consumer)
  uint32_t fifoTail;   // frames taken (producer)
};

static inline uint32_t snes_ld(const uint32_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static inline void snes_st(uint32_t* p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

void snes_apuAsyncEnable(Snes* snes) {
  SnesApuAsync* a = SNES_ALLOC_FAST(sizeof(SnesApuAsync));
  a->head = a->done = 0;
  a->fifoHead = a->fifoTail = 0;
  a->fifo = SNES_ALLOC_SLOW(APU_FIFO * SNES_SAMPLES_PER_FRAME * 2 * sizeof(int16_t));
  snes->apuAsync = a;
}

static uint32_t snes_apuPost(Snes* snes, uint32_t type, uint32_t arg) {
  SnesApuAsync* a = snes->apuAsync;
  while(a->head - snes_ld(&a->done) >= APU_CMDS) {}
  ApuCmd* c = &a->cmd[a->head & (APU_CMDS - 1)];
  c->when = snes_now(snes);
  c->type = type;
  c->arg = arg;
  snes_st(&a->head, a->head + 1);
  return a->head;
}

static void snes_apuWait(Snes* snes, uint32_t seq) {
  while((int32_t) (snes_ld(&snes->apuAsync->done) - seq) < 0) {}
}

void snes_apuAsyncDrain(Snes* snes) {
  if(snes->apuAsync) snes_apuWait(snes, snes->apuAsync->head);
}

SNES_HOT bool snes_apuAsyncStep(Snes* snes) {
  SnesApuAsync* a = snes->apuAsync;
  uint32_t done = a->done, head = snes_ld(&a->head);
  if(done == head) return false;
  while(done != head) {
    const ApuCmd* c = &a->cmd[done & (APU_CMDS - 1)];
    snes_apuRunTo(snes, c->when);
    if(c->type == APU_CMD_WRITE) {
      snes->apu->inPorts[c->arg >> 8] = c->arg & 0xff;
    } else if(c->type == APU_CMD_FRAME) {
      while(a->fifoHead - snes_ld(&a->fifoTail) >= APU_FIFO) {}   // the frontend is behind
      dsp_getSamples(snes->apu->dsp, a->fifo + (a->fifoHead % APU_FIFO) * SNES_SAMPLES_PER_FRAME * 2,
                     SNES_SAMPLES_PER_FRAME);
      snes_st(&a->fifoHead, a->fifoHead + 1);
    }
    done++;
    snes_st(&a->done, done);
  }
  return true;
}

bool snes_apuAsyncSamples(Snes* snes, int16_t* out, bool wait) {
  SnesApuAsync* a = snes->apuAsync;
  while(snes_ld(&a->fifoHead) == a->fifoTail) {
    if(!wait) return false;
  }
  memcpy(out, a->fifo + (a->fifoTail % APU_FIFO) * SNES_SAMPLES_PER_FRAME * 2,
         SNES_SAMPLES_PER_FRAME * 2 * sizeof(int16_t));
  snes_st(&a->fifoTail, a->fifoTail + 1);
  return true;
}

static void snes_doAutoJoypad(Snes* snes) {
  memset(snes->portAutoRead, 0, sizeof(snes->portAutoRead));
  // latch controllers
  input_latch(snes->input1, true);
  input_latch(snes->input2, true);
  input_latch(snes->input1, false);
  input_latch(snes->input2, false);
  for(int i = 0; i < 16; i++) {
    uint8_t val = input_read(snes->input1);
    snes->portAutoRead[0] |= ((val & 1) << (15 - i));
    snes->portAutoRead[2] |= (((val >> 1) & 1) << (15 - i));
    val = input_read(snes->input2);
    snes->portAutoRead[1] |= ((val & 1) << (15 - i));
    snes->portAutoRead[3] |= (((val >> 1) & 1) << (15 - i));
  }
}

uint8_t snes_readBBus(Snes* snes, uint8_t adr) {
  if(adr < 0x40) {
    return ppu_read(snes->ppu, adr);
  }
  if(adr < 0x80) {
    // catch up the apu before reading
    if(snes->apuAsync) snes_apuWait(snes, snes_apuPost(snes, APU_CMD_CATCHUP, 0));
    else snes_catchupApu(snes);
    return snes->apu->outPorts[adr & 0x3];
  }
  if(adr == 0x80) {
    uint8_t ret = snes->ram[snes->ramAdr++];
    snes->ramAdr &= 0x1ffff;
    return ret;
  }
  return snes->openBus;
}

void snes_writeBBus(Snes* snes, uint8_t adr, uint8_t val) {
  if(adr < 0x40) {
    ppu_write(snes->ppu, adr, val);
    return;
  }
  if(adr < 0x80) {
    // catch up the apu before writing
    if(snes->apuAsync) {
      snes_apuPost(snes, APU_CMD_WRITE, ((adr & 0x3) << 8) | val);
      return;
    }
    snes_catchupApu(snes);
    snes->apu->inPorts[adr & 0x3] = val;
    return;
  }
  switch(adr) {
    case 0x80: {
      snes->ram[snes->ramAdr++] = val;
      snes->ramAdr &= 0x1ffff;
      break;
    }
    case 0x81: {
      snes->ramAdr = (snes->ramAdr & 0x1ff00) | val;
      break;
    }
    case 0x82: {
      snes->ramAdr = (snes->ramAdr & 0x100ff) | (val << 8);
      break;
    }
    case 0x83: {
      snes->ramAdr = (snes->ramAdr & 0x0ffff) | ((val & 1) << 16);
      break;
    }
  }
}

static uint8_t snes_readReg(Snes* snes, uint16_t adr) {
  switch(adr) {
    case 0x4210: {
      uint8_t val = 0x2; // CPU version (4 bit)
      val |= snes->inNmi << 7;
      snes->inNmi = false;
      return val | (snes->openBus & 0x70);
    }
    case 0x4211: {
      uint8_t val = snes->inIrq << 7;
      snes->inIrq = false;
      cpu_setIrq(snes->cpu, false);
      return val | (snes->openBus & 0x7f);
    }
    case 0x4212: {
      uint8_t val = (snes->autoJoyEnd > snes_now(snes));
      val |= (snes->hPos < 4 || snes->hPos >= 1096) << 6;
      val |= snes->inVblank << 7;
      return val | (snes->openBus & 0x3e);
    }
    case 0x4213: {
      return snes->ppuLatch << 7; // IO-port
    }
    case 0x4214: {
      return snes->divideResult & 0xff;
    }
    case 0x4215: {
      return snes->divideResult >> 8;
    }
    case 0x4216: {
      return snes->multiplyResult & 0xff;
    }
    case 0x4217: {
      return snes->multiplyResult >> 8;
    }
    case 0x4218:
    case 0x421a:
    case 0x421c:
    case 0x421e: {
      return snes->portAutoRead[(adr - 0x4218) / 2] & 0xff;
    }
    case 0x4219:
    case 0x421b:
    case 0x421d:
    case 0x421f: {
      return snes->portAutoRead[(adr - 0x4219) / 2] >> 8;
    }
    default: {
      return snes->openBus;
    }
  }
}

static void snes_writeReg(Snes* snes, uint16_t adr, uint8_t val) {
  if(adr == 0x4200 || (adr >= 0x4207 && adr <= 0x420a)) snes->plainLimit = 0;
  switch(adr) {
    case 0x4200: {
      snes->autoJoyRead = val & 0x1;
      if(!snes->autoJoyRead) snes->autoJoyEnd = snes_now(snes);
      snes->hIrqEnabled = val & 0x10;
      snes->vIrqEnabled = val & 0x20;
      if(!snes->hIrqEnabled && !snes->vIrqEnabled) {
        snes->inIrq = false;
        cpu_setIrq(snes->cpu, false);
      }
      // if nmi is enabled while inNmi is still set, immediately generate nmi
      if(!snes->nmiEnabled && (val & 0x80) && snes->inNmi) {
        cpu_nmi(snes->cpu);
      }
      snes->nmiEnabled = val & 0x80;
      break;
    }
    case 0x4201: {
      if(!(val & 0x80) && snes->ppuLatch) {
        // latch the ppu
        ppu_read(snes->ppu, 0x37);
      }
      snes->ppuLatch = val & 0x80;
      break;
    }
    case 0x4202: {
      snes->multiplyA = val;
      break;
    }
    case 0x4203: {
      snes->multiplyResult = snes->multiplyA * val;
      break;
    }
    case 0x4204: {
      snes->divideA = (snes->divideA & 0xff00) | val;
      break;
    }
    case 0x4205: {
      snes->divideA = (snes->divideA & 0x00ff) | (val << 8);
      break;
    }
    case 0x4206: {
      if(val == 0) {
        snes->divideResult = 0xffff;
        snes->multiplyResult = snes->divideA;
      } else {
        snes->divideResult = snes->divideA / val;
        snes->multiplyResult = snes->divideA % val;
      }
      break;
    }
    case 0x4207: {
      snes->hTimer = (snes->hTimer & 0x100) | val;
      break;
    }
    case 0x4208: {
      snes->hTimer = (snes->hTimer & 0x0ff) | ((val & 1) << 8);
      break;
    }
    case 0x4209: {
      snes->vTimer = (snes->vTimer & 0x100) | val;
      break;
    }
    case 0x420a: {
      snes->vTimer = (snes->vTimer & 0x0ff) | ((val & 1) << 8);
      break;
    }
    case 0x420b: {
      dma_startDma(snes->dma, val, false);
      break;
    }
    case 0x420c: {
      dma_startDma(snes->dma, val, true);
      break;
    }
    case 0x420d: {
      snes->fastMem = val & 0x1;
      break;
    }
    default: {
      break;
    }
  }
}

SNES_HOT static uint8_t snes_rread(Snes* snes, uint32_t adr) {
  uint8_t bank = adr >> 16;
  adr &= 0xffff;
  if(bank == 0x7e || bank == 0x7f) {
    return snes->ram[((bank & 1) << 16) | adr]; // ram
  }
  if(bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) {
    if(adr < 0x2000) {
      return snes->ram[adr]; // ram mirror
    }
    if(adr >= 0x2100 && adr < 0x2200) {
      return snes_readBBus(snes, adr & 0xff); // B-bus
    }
    if(adr == 0x4016) {
      return input_read(snes->input1) | (snes->openBus & 0xfc);
    }
    if(adr == 0x4017) {
      return input_read(snes->input2) | (snes->openBus & 0xe0) | 0x1c;
    }
    if(adr >= 0x4200 && adr < 0x4220) {
      return snes_readReg(snes, adr); // internal registers
    }
    if(adr >= 0x4300 && adr < 0x4380) {
      return dma_read(snes->dma, adr); // dma registers
    }
  }
  // read from cart
  return cart_read(snes->cart, bank, adr);
}

SNES_HOT void snes_write(Snes* snes, uint32_t adr, uint8_t val) {
  snes->openBus = val;
  uint8_t bank = adr >> 16;
  adr &= 0xffff;
  if(bank == 0x7e || bank == 0x7f) {
    snes->ram[((bank & 1) << 16) | adr] = val; // ram
  }
  if(bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) {
    if(adr < 0x2000) {
      snes->ram[adr] = val; // ram mirror
    }
    if(adr >= 0x2100 && adr < 0x2200) {
      snes_writeBBus(snes, adr & 0xff, val); // B-bus
    }
    if(adr == 0x4016) {
      input_latch(snes->input1, val & 1); // input latch
      input_latch(snes->input2, val & 1);
    }
    if(adr >= 0x4200 && adr < 0x4220) {
      snes_writeReg(snes, adr, val); // internal registers
    }
    if(adr >= 0x4300 && adr < 0x4380) {
      dma_write(snes->dma, adr, val); // dma registers
    }
  }
  // write to cart
  cart_write(snes->cart, bank, adr, val);
}

static inline int snes_getAccessTime(Snes* snes, uint32_t adr) {
  uint8_t bank = adr >> 16;
  adr &= 0xffff;
  if((bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) && adr < 0x8000) {
    // 00-3f,80-bf:0-7fff
    if(adr < 0x2000 || adr >= 0x6000) return 8; // 0-1fff, 6000-7fff
    if(adr < 0x4000 || adr >= 0x4200) return 6; // 2000-3fff, 4200-5fff
    return 12; // 4000-41ff
  }
  // 40-7f,co-ff:0000-ffff, 00-3f,80-bf:8000-ffff
  return (snes->fastMem && bank >= 0x80) ? 6 : 8; // depends on setting in banks 80+
}

SNES_HOT uint8_t snes_read(Snes* snes, uint32_t adr) {
  uint8_t val = snes_rread(snes, adr);
  snes->openBus = val;
  return val;
}

// dma_handleDma does nothing unless one of these is set; it runs on every
// CPU access, so test them before paying for the call.
static inline bool snes_dmaPending(Snes* snes) {
  Dma* dma = snes->dma;
  return dma->pendingWord != 0;
}

SNES_HOT SNES_INLINE void snes_cpuIdle(void* mem, bool waiting) {
  Snes* snes = (Snes*) mem;
  SNES_PROF_COUNT(SNES_CNT_IDLE);
  if(snes_dmaPending(snes)) dma_handleDma(snes->dma, 6);
  snes_runCyclesFast(snes, 6);
  if(!waiting) return;
  // WAI/STP: the CPU would come straight back for another 6-cycle idle until
  // an interrupt is wanted. Take those idles in one go while they stay in
  // the current plain run (no event, no DMA, no DRAM refresh crossing).
  Cpu* cpu = snes->cpu;
  while(
    !cpu->irqWanted && !cpu->nmiWanted && !snes_dmaPending(snes) &&
    snes->hPos + 6 <= snes->plainLimit && !(snes->hPos < 536 && snes->hPos + 6 >= 536)
  ) {
    SNES_PROF_COUNT(SNES_CNT_IDLE);
    snes_plainSteps(snes, 3);
  }
}

// WRAM byte for adr, or NULL: banks 7e/7f, and 0000-1fff of the system
// banks (00-3f, 80-bf).
static inline uint8_t* snes_wramPtr(Snes* snes, uint32_t adr) {
  uint8_t bank = adr >> 16;
  if((bank & 0xfe) == 0x7e) return &snes->ram[adr & 0x1ffff];
  if(!(bank & 0x40) && (adr & 0xffff) < 0x2000) return &snes->ram[adr & 0x1fff];
  return NULL;
}

SNES_HOT SNES_INLINE uint8_t snes_cpuRead(void* mem, uint32_t adr) {
  Snes* snes = (Snes*) mem;
  SNES_PROF_COUNT(SNES_CNT_READ);
  int cycles = snes_getAccessTime(snes, adr);
  if(snes_dmaPending(snes)) dma_handleDma(snes->dma, cycles);
  snes_runCyclesFast(snes, cycles);
  uint8_t* p = snes_wramPtr(snes, adr);
  if(!p) {
    uint8_t* rom = snes->romMap[(adr >> 15) & 0x1ff];
    if(!rom) {
      SNES_PROF_COUNT(SNES_CNT_SLOWREAD);
      return snes_read(snes, adr);
    }
    p = &rom[adr & 0x7fff];
  }
  snes->openBus = *p;
  return *p;
}

SNES_HOT SNES_INLINE void snes_cpuWrite(void* mem, uint32_t adr, uint8_t val) {
  Snes* snes = (Snes*) mem;
  SNES_PROF_COUNT(SNES_CNT_WRITE);
  int cycles = snes_getAccessTime(snes, adr);
  if(snes_dmaPending(snes)) dma_handleDma(snes->dma, cycles);
  snes_runCyclesFast(snes, cycles);
  uint8_t* p = snes_wramPtr(snes, adr);
  if(p) {
    *p = val;
    snes->openBus = val;
    return;
  }
  SNES_PROF_COUNT(SNES_CNT_SLOWWRITE);
  snes_write(snes, adr, val);
}

// debugging

void snes_runCpuCycle(Snes* snes) {
  cpu_runOpcode(snes->cpu);
}

void snes_runSpcCycle(Snes* snes) {
  // TODO: apu catchup is not aware of this, SPC runs extra cycle(s)
  spc_runOpcode(snes->apu->spc);
}
