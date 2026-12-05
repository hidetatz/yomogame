#pragma once

// Board pins and panel size (V2 board). LCD pins are not here: TFT_eSPI
// needs them at library build time, so they live in platformio.ini's
// build_flags.
//
// GPIO0 (BOOT), EN, USB_D-/D+ (native USB) and GPIO35-37 (octal PSRAM) are
// wired but are not application GPIOs, so they don't appear below.

// hardware/kicad/yomogame_v2/yomogame_v2.kicad_sch (design_v2.md sec 7)
#define SCREEN_W 320
#define SCREEN_H 240

namespace board {
const int btnA = 16;
const int btnB = 15;
const int btnStart = 18;
const int btnSelect = 17;
const int btnRight = 7;
const int btnUp = 6;
const int btnDown = 5;
const int btnLeft = 4;
const int btnVolUp = 38;
const int btnVolDown = 39;

const int pinI2SBCLK = 11;
const int pinI2SLRC = 12;
const int pinI2SDIN = 10;

const int pinSdCs = 40;
const int pinSdMiso = 2;
const int pinSdSck = 42;
const int pinSdMosi = 41;
const int pinSdCd = 1;           // DET_B; DET_A is GND. No external pull-up.

// BQ25895 charger (U2), I2C with 4.7k pull-ups on the board.
const int pinI2cSda = 3;
const int pinI2cScl = 9;
} // namespace board
