#pragma once

// Board-specific pins and panel size. Select the board with the PlatformIO
// environment (platformio.ini), which defines YOMOGAME_BOARD_V1 or
// YOMOGAME_BOARD_V2. LCD pins are not here: TFT_eSPI needs them at library
// build time, so they live in each environment's build_flags.
//
// GPIO0 (BOOT), EN, USB_D-/D+ (native USB) and GPIO35-37 (octal PSRAM) are
// wired on both boards but are not application GPIOs, so they don't appear
// below.

#if defined(YOMOGAME_BOARD_V1)

// hardware/kicad/yomogame/yomogame.kicad_sch (design.md)
#define SCREEN_W 240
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
const int btnVolUp = 21;
const int btnVolDown = 47;

const int pinI2SBCLK = 46;
const int pinI2SLRC = 9;
const int pinI2SDIN = 3;

const int pinSdCs = 38;
const int pinSdMiso = 40;
const int pinSdSck = 41;
const int pinSdMosi = 39;
const int pinSdCd = -1;          // no card-detect wired

// VBAT_SENSE: 100k/100k divider off VSYS_SW, on an ADC1-capable pin.
const int pinVbatSense = 8;
} // namespace board

#elif defined(YOMOGAME_BOARD_V2)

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

#else
#error "Define YOMOGAME_BOARD_V1 or YOMOGAME_BOARD_V2 (see platformio.ini)"
#endif
