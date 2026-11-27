// Thin interface the host runner drives, so the LakeSnes reference
// (core_lakesnes.c) and the yomogame core (later, src/snes/) can be swapped
// at link time and compared frame by frame.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Output frame: 256 x SNESCORE_H, RGB565 (native endian), main-screen pixels.
// 239-line (overscan) frames are kept in full; 224-line frames leave the rest
// black, matching what the device would show.
#define SNESCORE_W 256
#define SNESCORE_H 239

// Joypad bits, in the order the SNES shifts them out (bit 0 = B).
enum {
  PAD_B = 1 << 0, PAD_Y = 1 << 1, PAD_SELECT = 1 << 2, PAD_START = 1 << 3,
  PAD_UP = 1 << 4, PAD_DOWN = 1 << 5, PAD_LEFT = 1 << 6, PAD_RIGHT = 1 << 7,
  PAD_A = 1 << 8, PAD_X = 1 << 9, PAD_L = 1 << 10, PAD_R = 1 << 11,
};

const char* snescore_name(void);
bool snescore_init(void);
bool snescore_load(const uint8_t* rom, int len);
// Takes ownership of `rom` (malloc'd); avoids a copy where the core can.
bool snescore_load_owned(uint8_t* rom, int len);
void snescore_set_pad(uint16_t pad);
void snescore_run_frame(void);
// Copies the last frame out; returns its visible height (224 or 239).
int snescore_frame(uint16_t* out /* SNESCORE_W * SNESCORE_H */);
// Interleaved stereo s16 for the frame just run (with async rendering, the
// next frame's in order, waiting for it; frames must be 534 then).
void snescore_samples(int16_t* out, int frames);
// The next frame's 534 stereo samples if ready, without waiting (async).
bool snescore_samples_ready(int16_t* out);
// Battery-backed cart RAM (NULL, size 0 if none), live: read it to save,
// write it after loading the ROM to restore a save.
uint8_t* snescore_sram(int* size);
// Save state: returns its size and a malloc'd buffer in *out (caller frees).
int snescore_save_state(uint8_t** out);
bool snescore_load_state(const uint8_t* data, int len);

// Optional: render PPU lines, and run the APU, on another thread. Returns a handle to pass to
// snescore_async_worker on that thread (which never returns), or NULL if the
// core can't. snescore_frame waits for the frame's lines.
void* snescore_async_enable(void);
void snescore_async_worker(void* handle);
// Frame skipping: the next snescore_run_frame emulates but doesn't render
// (the emulation itself is unchanged; the frame just isn't drawn, and with
// async rendering snescore_prev_frame* return nothing for it).
// snescore_render_idle: a good time to render the next frame (always true
// without async rendering): the render thread has at most one frame asked
// of it still to finish, or with snescore_latest_frame, the last drawn
// frame has been taken.
// The request takes effect at the next frame start, so a frame is drawn or
// skipped as a whole; snescore_frame_rendered says whether the frame the
// last snescore_run_frame ended in is drawn.
void snescore_skip_render(bool skip);
bool snescore_render_idle(void);
bool snescore_frame_rendered(void);

// Pipelined alternative to snescore_frame with async rendering: copies the
// frame *before* the one just run (waiting only for that one), so the
// worker can still be rendering the newest frame. Returns its height, or 0
// if there is none (first frame, already fetched, or not async). Fetch the
// last frame with snescore_frame, which also ends the pipelining.
int snescore_prev_frame(uint16_t* out);
// The same without the copy: the frame's first *h rows (256 wide), valid
// until the next snescore_run_frame; NULL if there is none.
const uint16_t* snescore_prev_frame_ref(int* h);
// The same without waiting: NULL (and the frame dropped) if it isn't drawn
// yet - for frame skipping, where the emulation shouldn't wait on drawing.
const uint16_t* snescore_prev_frame_ready(int* h);
// For a display that just wants the newest picture: the most recently
// drawn frame once it is finished (however many frames ago), each at most
// once, never waiting; NULL if there is none new. Its field is kept from
// being drawn over until then. Use this or the snescore_prev_frame* calls.
const uint16_t* snescore_latest_frame(int* h);

// snes9x core (src/snes9x) only: the audio rate, set before snescore_init
// (default 32040), and mono samples mixed on demand at that rate - from any
// thread, while the emulation runs (the mixer works from the DSP's state).
void snescore_set_audio_rate(int hz);
void snescore_mix_mono(int16_t* out, int frames);

#ifdef __cplusplus
}
#endif
