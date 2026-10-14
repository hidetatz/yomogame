#pragma once

#include <SPI.h>

#include "../board.h"

// The DSN emulator's compile-time sound path (built-in i2s_driver_install) is
// disabled: audio is bridged into audio::Audio via nes_audio_push() instead.
#define ENABLE_SOUND 0

// SD card has its own dedicated SPI bus, separate from the LCD (TFT_eSPI owns
// the other hardware SPI peripheral via TFT_SCLK/TFT_MOSI). Pins per board.
#define SD_CS   board::pinSdCs
#define SD_MISO board::pinSdMiso
#define SD_SCK  board::pinSdSck
#define SD_MOSI board::pinSdMosi

// Lazily-initialised SPI bus for the SD card. Shared by nes_scene.h and
// gb_scene.h (whichever scene runs first performs the one-time begin()).
inline SPIClass& sd_spi_bus() {
  static SPIClass bus(HSPI);
  static bool started = false;
  if (!started) {
    bus.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
    started = true;
  }
  return bus;
}

// Card-detect switch, where the board has one (V2: DET_B on SD_CD, DET_A on
// GND, no external pull-up). Only used to tell "no card" apart from "mount
// failed" in the error message, so a wrong polarity guess is harmless.
// Returns true if a card is present or the board can't tell.
inline bool sd_card_present() {
  if (board::pinSdCd < 0) return true;
  pinMode(board::pinSdCd, INPUT_PULLUP);
  delayMicroseconds(50);
  return digitalRead(board::pinSdCd) == LOW;   // switch closes to GND when a card is in
}

// Error text for a failed SD.begin().
inline const char* sd_mount_error() {
  return sd_card_present() ? "SD MOUNT FAILED" : "NO SD CARD";
}
