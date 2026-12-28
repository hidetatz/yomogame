#pragma once

#include <stdint.h>

// Glue between the (C) Nofrendo/DSN emulator and the (C++) yomogame shell.
// Implementations live in nes_scene.h (video/audio/frame hooks) and
// nes_controller.cpp (input).

#ifdef __cplusplus
extern "C" {
#endif

// The 256x240 RGB565 buffer the emulator should render this frame into
// (double-buffered; may change frame to frame). NULL if unavailable.
uint16_t* nes_framebuffer(void);

// Hand the just-rendered frame to the display task (called from osd.cpp
// vid_flush, on the emulator task).
void nes_blit_frame(const uint16_t* rgb565_240x240);

// Hand `samples` mono int16 samples (emulator sample rate) to the audio bridge.
void nes_audio_push(const int16_t* mono, int samples);

// Called at the end of every vid_flush (emulator task) — used to redraw the
// volume overlay on top of the just-pushed frame.
void nes_post_frame(void);

// --- the in-game menu and two-player (nes_scene.h; nes.c's frame loop) ---

enum { NES_LINK_NORMAL = 0, NES_LINK_SESSION = 1, NES_LINK_RESYNC = 2 };

// Once per pass of the frame loop: opens the in-game menu if asked for
// (both volume buttons), steps two-player. NORMAL: run as usual; SESSION:
// a two-player frame (frame_begin / end); RESYNC: nothing this pass, and
// the timer's ticks meanwhile are not to be caught up with.
int nes_link_poll(void);
// A session's frame: both controllers set; 1 draw it, 0 don't, -1 no frame
// this pass (the other side gone, or the menu wanted).
int nes_link_frame_begin(void);
void nes_link_frame_end(void);
// Whether a session runs (osd.cpp: the controllers and sound are its).
int nes_link_in_session(void);

// nes.c
void nes_link_power_on(unsigned seed);
uint8_t* nes_link_sram(int* size);
uint32_t nes_link_state_hash(void);

// osd.cpp
void osd_set_pads(int p1, int p2);          // both controllers (INP_PAD_* bits)
void osd_mix_frame(int samples);            // a frame's sound, made and sent
void osd_draw_picture(uint16_t* fb);        // the current picture into fb

// Current controller state as HW_MASK_* bits (see osd.cpp).
int nes_get_gamepad_state(void);
void setup_controller(void);

#ifdef __cplusplus
}
#endif
