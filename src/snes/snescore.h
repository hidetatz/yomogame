// The SNES core's interface (src/snes9x/yomo_core.c), as the SNES scene
// (snes_scene.h) and the host runner (tools/snes/snesrun.c) drive it.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Output frame: 256 x SNESCORE_H, RGB565 (native endian). 224-line frames
// leave the rows below black.
#define SNESCORE_W 256
#define SNESCORE_H 239

// Joypad bits, in the order the SNES shifts them out (bit 0 = B).
enum {
  PAD_B = 1 << 0, PAD_Y = 1 << 1, PAD_SELECT = 1 << 2, PAD_START = 1 << 3,
  PAD_UP = 1 << 4, PAD_DOWN = 1 << 5, PAD_LEFT = 1 << 6, PAD_RIGHT = 1 << 7,
  PAD_A = 1 << 8, PAD_X = 1 << 9, PAD_L = 1 << 10, PAD_R = 1 << 11,
};

const char* snescore_name(void);
// The audio rate, set before snescore_init (default 32040).
void snescore_set_audio_rate(int hz);
bool snescore_init(void);
// Takes ownership of `rom` (malloc'd; used in place).
bool snescore_load_owned(uint8_t* rom, int len);
// Power-on reset (the cart RAM kept).
void snescore_reset(void);
void snescore_set_pad(uint16_t pad);
// Controller 2 (SNES two-player).
void snescore_set_pad2(uint16_t pad);
// A hash of the game-visible state (work RAM, sound RAM, CPU registers):
// equal on two devices that ran the same frames on the same inputs.
uint32_t snescore_state_hash(void);
// Emulates one frame (to the start of vblank).
void snescore_run_frame(void);

// Frame skipping: the next snescore_run_frame emulates but doesn't draw.
// snescore_frame_rendered: whether the frame just run was drawn.
// snescore_render_idle: whether an output frame is free to draw into (the
// display holds one, one may be waiting for it).
void snescore_skip_render(bool skip);
bool snescore_frame_rendered(void);
bool snescore_render_idle(void);
// Copies the newest drawn frame out; returns its height (224 or 239).
int snescore_frame(uint16_t* out /* SNESCORE_W * SNESCORE_H */);
// For a display: the newest drawn frame, once (NULL if none new since the
// last call); it isn't drawn over until the next call returns another.
const uint16_t* snescore_latest_frame(int* h);

// Audio, mixed on demand from the DSP's state at the moment - from any
// thread, while the emulation runs: interleaved stereo, and mono.
void snescore_samples(int16_t* out, int frames);
void snescore_mix_mono(int16_t* out, int frames);

// Battery-backed cart RAM (NULL, size 0 if none), live: read it to save,
// write it after loading the ROM to restore a save.
uint8_t* snescore_sram(int* size);

// Drawing on two cores: snescore_async_enable returns a handle for
// snescore_async_worker, which runs on the other core (or thread) and never
// returns; from then on each block of lines is drawn by both (gfx.c).
void* snescore_async_enable(void);
void snescore_async_worker(void* handle);

// SPC7110 carts: new compressed streams decoded ahead on another core.
// snescore_spc7110_worker registers kick (which must wake a task that
// calls snescore_spc7110_work) and returns 1, or 0 for other carts (no
// task needed). Call after loading the ROM.
int snescore_spc7110_worker(void (*kick)(void));
void snescore_spc7110_work(void);

#ifdef __cplusplus
}
#endif
