// The SNES core (src/snes) compiled as one unit for the firmware; src/snes/
// itself is kept out of the build (platformio.ini), since its files are
// also built one by one on the host (tools/snes) and as one profiled unit
// by the benchmark (src/snesbench/core_prof.c).
//
// SNES_DEVICE_ALLOC: buffers through snes_alloc_fast/slow (defined by the
// SNES scene, src/snes/snes_scene.h) and hot code in IRAM; SNES_UNITY: the
// bus path forced inline.
#pragma GCC optimize("O2")

#define SNES_DEVICE_ALLOC 1
#define SNES_UNITY 1

// The opcode switches (cpu.c, spc.c) as jump tables, not compare trees:
// ESP-IDF builds without them by default (tables live in flash, unusable
// from IRAM while the cache is off), which only matters for ISRs.
#pragma GCC optimize("jump-tables")

#include "snes/snes_rename.h"   // no clashes with the NES core's apu_*/ppu_*

#include "snes/cpu.c"
#include "snes/spc.c"
#include "snes/dsp.c"
#include "snes/apu.c"
#include "snes/dma.c"
#include "snes/ppu.c"
#include "snes/cart.c"
#include "snes/input.c"
#include "snes/statehandler.c"
#include "snes/snes.c"
#include "snes/snes_other.c"
#include "snes/core.c"
