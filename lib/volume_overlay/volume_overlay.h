#pragma once

#include <Arduino.h>
#include <TFT_eSPI.h>

#include <audio.h>

namespace volui {

class VolumeOverlay {
  public:
    int width;
    int height;
    int x;
    int y;

    VolumeOverlay(audio::Audio& audio, int width, int height, int x, int y) : audio(audio), width(width), height(height), x(x), y(y) {}

    void tick(TFT_eSPI& tft, uint16_t clear_color) {
      uint32_t seq = audio.volume_generation();
      if (seq != last_seq) { last_seq = seq; visible_until = millis() + 1200; }

      bool visible = (int32_t)(millis() - visible_until) < 0;
      if (visible)    { draw(tft); shown = true; }
      else if (shown) { tft.fillRect(x, y, width, height, clear_color); shown = false; }
    }

    // Take the volume as it is now without showing it: for an overlay that
    // wasn't ticked for a while (another one was drawing), so a change made
    // meanwhile doesn't pop it up later.
    void sync() { last_seq = audio.volume_generation(); }

  private:
    audio::Audio& audio;

    uint32_t last_seq = 0;
    uint32_t visible_until = 0;
    bool shown = false;
    TFT_eSprite* sprite = nullptr;

    void draw(TFT_eSPI& tft) {
      if (!sprite) {
        sprite = new TFT_eSprite(&tft);
        sprite->createSprite(width, height);
      }

      int max = audio.max_volume();
      int vol = audio.current_volume();
      sprite->fillSprite(TFT_DARKGREY);
      sprite->drawRect(0, 0, width, height, TFT_LIGHTGREY);
      if (height > width) {   // upright: filled from the bottom
        int filled = (height - 4) * vol / max;
        sprite->fillRect(2, height - 2 - filled, width - 4, filled, TFT_BLUE);
      } else {
        int filled = (width - 4) * vol / max;
        sprite->fillRect(2, 2, filled, height - 4, TFT_BLUE);
      }
      sprite->pushSprite(x, y);
    }
};

} // namespace volui
