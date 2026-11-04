// Peanut-GB build options shared by every translation unit that includes
// peanut_gb.h. PEANUT_FULL_GBC_SUPPORT changes the layout of struct gb_s
// (bigger WRAM/VRAM, the cgb register block), so gb_core.c (implementation)
// and gb_scene.h (header-only user) must agree on it -- keep it here only.
#pragma once

// Game Boy Color support (from Peanut-GB's cgb branch). Carts flagged as
// CGB (0x80 / 0xC0 at 0x143) run in colour; DMG carts are unaffected.
#define PEANUT_FULL_GBC_SUPPORT 1

// Store CGB palette colours (xBBBBBGGGGGRRRRR) directly as big-endian RGB565,
// the format FramePusher sends to the panel, so the line callback is a plain
// table lookup. Converted once per palette write instead of once per pixel.
#define PEANUT_GB_CGB_COLOUR(c) gb_cgb_to_be565(c)
static inline unsigned short gb_cgb_to_be565(unsigned int c) {
  unsigned int r = c & 0x1F, g = (c >> 5) & 0x1F, b = (c >> 10) & 0x1F;
  unsigned int v = (r << 11) | (g << 6) | ((g >> 4) << 5) | b;
  return (unsigned short)(((v << 8) | (v >> 8)) & 0xFFFF);
}

// Run the emulator hot path (~22KB: CPU step, memory read/write, line
// renderer) from IRAM. ESP32-S3 executes flash code through a 16KB
// instruction cache shared by both cores, which these alone overflow, so
// from flash they keep missing the cache.
#if defined(ESP_PLATFORM)
#define PGB_HOT __attribute__((section(".iram1.peanut_gb")))
#endif
