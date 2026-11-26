#ifndef SNES_PROF_H
#define SNES_PROF_H

#include <stdint.h>

// Optional cycle accounting inside the core, for the device benchmark
// (src/snesbench). Builds that define SNES_PROFILE provide the two functions;
// everywhere else the macros vanish.
enum { SNES_PROF_CPU, SNES_PROF_PPU, SNES_PROF_APU, SNES_PROF_DMA,
       SNES_PROF_OBJ, SNES_PROF_BG, SNES_PROF_WIN, SNES_PROF_COMP, SNES_PROF_N };

// Event counters (SNES_PROF_COUNT): how often the CPU-side paths run.
enum { SNES_CNT_OPCODE, SNES_CNT_READ, SNES_CNT_WRITE, SNES_CNT_IDLE,
       SNES_CNT_SLOWREAD, SNES_CNT_SLOWWRITE, SNES_CNT_FULLSTEP, SNES_CNT_SPCOP, SNES_CNT_N };

#ifdef SNES_PROFILE
int snes_prof_enter(int bucket);   // returns the bucket to go back to
void snes_prof_leave(int prev);
extern uint32_t snes_prof_count[SNES_CNT_N];
#define SNES_PROF_IN(b) int snesProfPrev_ = snes_prof_enter(b)
#define SNES_PROF_OUT() snes_prof_leave(snesProfPrev_)
#define SNES_PROF_COUNT(c) (snes_prof_count[c]++)
#else
#define SNES_PROF_IN(b) do {} while(0)
#define SNES_PROF_OUT() do {} while(0)
#define SNES_PROF_COUNT(c) do {} while(0)
#endif

#endif
