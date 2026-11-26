#ifndef SNES_ALLOC_H
#define SNES_ALLOC_H

#include <stdlib.h>

// Where the core's buffers go. On the device, FAST is internal RAM (state the
// emulation touches constantly) and SLOW is PSRAM (frame fields, ROM); on
// the host both are malloc. Builds that define SNES_DEVICE_ALLOC provide
// snes_alloc_fast/slow themselves.
#ifdef SNES_DEVICE_ALLOC
void* snes_alloc_fast(size_t n);
void* snes_alloc_slow(size_t n);
#define SNES_ALLOC_FAST(n) snes_alloc_fast(n)
#define SNES_ALLOC_SLOW(n) snes_alloc_slow(n)
#endif
#ifndef SNES_ALLOC_FAST
#define SNES_ALLOC_FAST(n) malloc(n)
#endif
#ifndef SNES_ALLOC_SLOW
#define SNES_ALLOC_SLOW(n) malloc(n)
#endif

#endif
