#ifndef SNES_PROF_H
#define SNES_PROF_H

// Optional cycle accounting inside the core, for the device benchmark
// (src/snesbench). Builds that define SNES_PROFILE provide the two functions;
// everywhere else the macros vanish.
enum { SNES_PROF_CPU, SNES_PROF_PPU, SNES_PROF_APU, SNES_PROF_DMA,
       SNES_PROF_OBJ, SNES_PROF_BG, SNES_PROF_WIN, SNES_PROF_COMP, SNES_PROF_N };

#ifdef SNES_PROFILE
int snes_prof_enter(int bucket);   // returns the bucket to go back to
void snes_prof_leave(int prev);
#define SNES_PROF_IN(b) int snesProfPrev_ = snes_prof_enter(b)
#define SNES_PROF_OUT() snes_prof_leave(snesProfPrev_)
#else
#define SNES_PROF_IN(b) do {} while(0)
#define SNES_PROF_OUT() do {} while(0)
#endif

#endif
