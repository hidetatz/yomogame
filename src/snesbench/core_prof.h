#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "../../tools/snes/snescore.h"
#include "../snes/snes_prof.h"

#ifdef __cplusplus
extern "C" {
#endif

// Cycles spent per subsystem, accumulated across prof_begin/prof_end pairs.
extern uint32_t prof_acc[SNES_PROF_N];
// Render worker (other core), cumulative since boot.
extern uint64_t prof_acc0[SNES_PROF_N];
void prof_begin(void);
void prof_end(void);
void bench_micro(void (*print)(const char* name, double cycles));

#ifdef __cplusplus
}
#endif
