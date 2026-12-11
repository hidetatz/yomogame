#pragma once

#include <TFT_eSPI.h>

#include <audio.h>
#include <input.h>
#include <volume_overlay.h>

#include "power.h"

namespace yomogame {

struct Context {
  TFT_eSPI& screen;
  audio::Audio& audio;
  input::Buttons& buttons;
  volui::VolumeOverlay& overlay;   // shell-owned; most scenes ignore it
  volui::VolumeOverlay& game_overlay;   // the games' (upright, right of the picture)
  power::Power& power;             // polled by the shell; scenes only read status()
};

class Scene {
  public:
    virtual ~Scene() = default;
    virtual void enter(Context&) {}
    virtual Scene* tick(Context&) = 0;
    virtual void exit(Context&) {}
    virtual bool owns_overlay() { return false; }
    // What the shell's volume overlay leaves behind when it goes away: the
    // scene's background there.
    virtual uint16_t overlay_bg() { return TFT_BLACK; }
    // The shell draws the battery badge right of the picture (battery_badge.h)
    // for scenes that draw the panel from the shell's task and keep clear of
    // that spot; scenes with a display task of their own draw it themselves.
    virtual bool shell_draws_battery() { return false; }
};

// Defined (inline) in yomogame.h, next to SelectScene, so game scenes (which
// don't include yomogame.h -- that would be circular, since yomogame.h
// includes them) can return to the game-select screen without knowing its
// concrete type.
Scene* make_select_scene();

} // namespace yomogame
