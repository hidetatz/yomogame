#include <Arduino.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <esp_system.h>

#include <audio.h>
#include <input.h>

#include "board.h"
#include "screen_area.h"
#include "yomogame.h"

// Pins and panel size are per board (board.h, selected by the PlatformIO
// environment). LCD pins are in platformio.ini build_flags, SD pins are
// used by src/nes/hw_config.h, and battery/charger access is in power.h.

void setup() {
  // serial setting
  Serial.begin(115200);
  Serial.printf("Reset reason: %d\n", esp_reset_reason());

  // screen setting
  static TFT_eSPI screen;
  screen.init();
  digitalWrite(TFT_BL, LOW); // hide stale GRAM contents until cleared below
  // Landscape. The 240x320 portrait panel is mounted with its FPC edge
  // to the right (seen from the front), which is rotation 1; if the picture
  // comes out upside down on real hardware, use 3.
  screen.setRotation(1);
  screen.fillScreen(TFT_BLACK);   // the whole panel, hidden columns too
  yomogame::screen_area::use(screen);
  digitalWrite(TFT_BL, HIGH);

  using namespace board;
  static input::Buttons buttons(btnA, btnB, btnStart, btnSelect, btnRight, btnUp, btnDown, btnLeft);
  static input::VolumeButtons volume_buttons(btnVolUp, btnVolDown);
  static audio::Audio audio(pinI2SBCLK, pinI2SLRC, pinI2SDIN, volume_buttons);

  static yomogame::MainLoop mainloop(screen, audio, buttons);
  mainloop.run(); // never returns
}

void loop() {
  while (true) delay(100);
}
