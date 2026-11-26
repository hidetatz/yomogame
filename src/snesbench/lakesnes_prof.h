#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "../../tools/snes/snescore.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { PROF_CPU, PROF_PPU, PROF_APU, PROF_DMA, PROF_N };

// Cycles spent per subsystem, accumulated across prof_begin/prof_end pairs.
extern uint32_t prof_acc[PROF_N];
void prof_begin(void);
void prof_end(void);

// Loads a ROM; consumes `rom` (malloc'd): adopted as the cart ROM when
// possible, freed otherwise.
bool bench_load_rom(uint8_t* rom, int len);

#ifdef __cplusplus
}
#endif
