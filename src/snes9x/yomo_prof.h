/* SNES_PROFILE builds (env:v2-snes-prof): CPU cycles spent rendering and
 * running the SPC700, summed until the scene reads and resets them. */
#ifndef YOMO_PROF_H
#define YOMO_PROF_H
#include <stdint.h>

extern uint32_t s9x_prof_render, s9x_prof_apu;

static inline uint32_t s9x_prof_ccount(void)
{
#ifdef __XTENSA__
   uint32_t c;
   __asm__ __volatile__("rsr %0, ccount" : "=r"(c));
   return c;
#else
   return 0;
#endif
}
#endif
