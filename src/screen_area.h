#pragma once

// The part of the panel the case shows (board.h: SCREEN_X0, SCREEN_W):
// TFT_eSPI draws through a viewport over it, so (0, 0) is its top left
// corner and width() is SCREEN_W. Use these instead of resetViewport() and
// setViewport() on the screen (a viewport there is within this area). Raw
// address windows (setAddrWindow, the SNES scene's own SPI) add SCREEN_X0
// themselves.

#include <TFT_eSPI.h>

#include "board.h"

namespace yomogame {
namespace screen_area {

// The whole area (after init/setRotation, which reset the viewport, and
// in place of resetViewport()).
inline void use(TFT_eSPI& s) { s.setViewport(SCREEN_X0, 0, SCREEN_W, SCREEN_H, true); }

// A viewport inside the area, in its coordinates.
inline void set(TFT_eSPI& s, int32_t x, int32_t y, int32_t w, int32_t h) { s.setViewport(SCREEN_X0 + x, y, w, h, true); }

}  // namespace screen_area
}  // namespace yomogame
