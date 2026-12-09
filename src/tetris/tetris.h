#pragma once

#include <atomic>
#include <optional>
#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include <TFT_eSPI.h>

#include <input.h>
#include <audio.h>

#include "../board.h"
#include "../menu_ui.h"
#include "../scene.h"
#include "../screen_area.h"

#include "tetris_common.h"
#include "tetris_buffer.h"
#include "tetris_logic.h"
#include "tetris_rendering.h"
#include "tetris_sound.h"
#include "tetris_records.h"

namespace yomogame {
namespace tetris {

enum class MenuFocusedItem { MODE, STARTING_LEVEL, GARBAGE_LINES };

class Play {
  public:
    TripleBuffer tb;
    std::atomic<bool> running{true};
    SemaphoreHandle_t done_sem;
    GameLogic logic;
    GameRenderer renderer;
    TaskHandle_t logic_task{nullptr};

    Play(GameMode mode, int level, Sound& sound, int garbage_lines,
         input::Buttons& buttons, TFT_eSPI& screen, DisplayParameters& dp) :
      done_sem(xSemaphoreCreateBinary()),
      logic(tb, mode, level, sound, garbage_lines, buttons, done_sem),
      renderer(tb, screen, dp, running) {}

    ~Play() { vSemaphoreDelete(done_sem); }

    void begin() {
      renderer.setup_screen();
      xTaskCreatePinnedToCore(logic_trampoline, "logic", 8192, this, 2, &logic_task, 1);
    }

    void render_frame() { renderer.render_frame(); }

    bool finished() { return xSemaphoreTake(done_sem, 0) == pdTRUE; }

    GameResult result() { return *logic.final_result; }

  private:
    static void logic_trampoline(void* p) { static_cast<Play*>(p)->logic.main_loop(); }
};

class TetrisScene : public Scene {
  public:
    void enter(Context& ctx) override {
      sound_ = new Sound(ctx.audio);
      sound_->begin();
      enter_menu(ctx);
    }

    Scene* tick(Context& ctx) override {
      switch (state_) {
        case State::MENU:      if (Scene* s = tick_menu(ctx)) return s; break;
        case State::COUNTDOWN: tick_countdown(ctx); break;
        case State::PLAYING:   tick_playing(ctx);   break;
        case State::RESULT:    tick_result(ctx);    break;
      }
      return this;
    }

    // The game draws from the shell's task, inside its 240x240 viewport:
    // the shell can draw the battery badge beside it. The setup screen has
    // the battery in its header.
    bool shell_draws_battery() override { return state_ != State::MENU; }
    uint16_t overlay_bg() override { return state_ == State::MENU ? ui::theme(ui::Sys::Tetris).screen : TFT_BLACK; }

    void exit(Context& ctx) override {
      if (panel_) { panel_->deleteSprite(); delete panel_; panel_ = nullptr; }
      if (row_) { row_->deleteSprite(); delete row_; row_ = nullptr; }
      delete play_; play_ = nullptr;
      ctx.audio.set_source(nullptr, nullptr);
      // the audio task may be in the old source's fill() for one more
      // buffer (256 frames, ~12ms): let it finish before Sound goes
      vTaskDelay(pdMS_TO_TICKS(30));
      delete sound_; sound_ = nullptr;
      screen_area::use(ctx.screen);
    }

  private:
    enum class State { MENU, COUNTDOWN, PLAYING, RESULT };

    static constexpr int kLayoutW = 240, kLayoutH = 240;

    State state_{State::MENU};
    DisplayParameters dp_ = disp_param_240x240;

    Sound* sound_{nullptr};
    Play* play_{nullptr};

    input::ButtonState prev_{};

    // The settings outlive the scene (a new one is made each time Tetris is
    // picked on the game-select screen): kept until power-off.
    static inline GameMode selected_mode_{GameMode::L99999};
    static inline int selected_level_{1};
    static inline int selected_garbage_{0};
    MenuFocusedItem focused_{MenuFocusedItem::MODE};
    bool menu_dirty_{true};

    unsigned long countdown_started_{0};
    int countdown_step_drawn_{-1};

    std::optional<GameResult> last_result_;
    bool new_best_{false};   // the last game set a record
    unsigned long result_ready_at_{0};
    bool result_drawn_{false};

    // The game's layout (disp_param_240x240) is 240x240; on the 320x240
    // panel it is drawn centred, with the sides left black. The
    // viewport offsets and clips every draw, sprites included. The setup
    // screen uses the whole panel.
    static void game_viewport(TFT_eSPI& s) {
      screen_area::use(s);
      s.fillScreen(TFT_BLACK);
      screen_area::set(s, (SCREEN_W - kLayoutW) / 2, (SCREEN_H - kLayoutH) / 2, kLayoutW, kLayoutH);
    }

    /* ---- setup screen (the menu design, src/menu_ui.h) ---- */

    static constexpr int kRowX = 12, kRowY0 = 42, kRowPitch = 42;   // label, then its options
    static constexpr int kChipW = 50, kChipH = 22, kChipGap = 5;
    // the animated well on the right (the 282px wide screen area: clear of
    // the rows, which end at kRowSpriteW)
    static constexpr int kPanelW = 80, kPanelH = 168, kPanelX = SCREEN_W - 10 - kPanelW, kPanelY = 44;
    static constexpr int kWell = 72;   // the well icon at 3/2
    // Starting level: the fall-speed table goes well past 20. Garbage: of
    // the well's 20 rows, at least 5 are left free.
    static constexpr int kLevelMin = 1, kLevelMax = 20;
    static constexpr int kGarbageMin = 0, kGarbageMax = 15;
    ui::KeyRepeat key_left_, key_right_;

    ui::Header header_;
    TFT_eSprite* panel_{nullptr};
    int panel_key_{-1};

    void enter_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Tetris);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Tetris, nullptr);
      s.fillRect(kPanelX, kPanelY, kPanelW, kPanelH, ui::rgb(0x081314));
      s.drawRect(kPanelX, kPanelY, kPanelW, kPanelH, ui::rgb(0x1e3d3b));
      ui::text(s, "BEST", kPanelX + 6, kPanelY + 10, t.dim, ui::rgb(0x081314), 1, ML_DATUM);
      best_drawn_ = -1;
      if (!panel_) {
        panel_ = new TFT_eSprite(&s);
        if (!panel_->createSprite(kWell, kWell)) { delete panel_; panel_ = nullptr; }
      }
      panel_key_ = -1;
      ui::key_hints(s, 231, t.dim, t.screen, t.key_a, "PLAY", t.key_b, "BACK");
      if (!row_) {
        row_ = new TFT_eSprite(&s);
        if (!row_->createSprite(kRowSpriteW, kRowSpriteH)) { delete row_; row_ = nullptr; }
      }
      for (int& k : row_key_) k = -1;
      focused_ = MenuFocusedItem::MODE;
      menu_dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    // The settings' rows are drawn into a sprite and sent whole (drawn on
    // the panel, each change flickered), and only the rows that changed.
    // (wide enough for the starting level's bar: 19 steps of 6px from kRowX + 52)
    static constexpr int kRowSpriteW = 180, kRowSpriteH = kRowPitch - 4;
    static_assert(kRowX + 3 * kChipW + 2 * kChipGap <= kRowSpriteW, "mode chips past the row");
    static_assert(kRowSpriteW + 8 <= kPanelX, "rows under the well's panel");
    TFT_eSprite* row_{nullptr};
    int row_key_[3]{-1, -1, -1};

    // One setting: its label (in the accent while focused, with a marker)
    // and its three options, the selected one filled.
    void menu_row(TFT_eSprite& s, const char* label, const char* const opts[3], int sel, bool focused) {
      const ui::Theme& t = ui::theme(ui::Sys::Tetris);
      int y = 2;
      s.fillSprite(t.screen);
      if (focused) ui::text(s, ">", 3, y + 3, t.accent, t.screen, 1, ML_DATUM);
      ui::text(s, label, kRowX, y + 3, focused ? t.accent : t.dim, t.screen, 1, ML_DATUM);
      for (int i = 0; i < 3; i++) {
        int x = kRowX + i * (kChipW + kChipGap), cy = y + 10;
        uint16_t bg = t.screen, fg = t.fg, edge = ui::rgb(0x2a5a57);
        if (i == sel && focused) { bg = t.accent; fg = t.screen; edge = t.accent; }
        else if (i == sel)       { bg = ui::blend(t.accent, t.screen, 70); fg = t.title; edge = bg; }
        s.fillRect(x, cy, kChipW, kChipH, bg);
        s.drawRect(x, cy, kChipW, kChipH, edge);
        ui::text(s, opts[i], x + kChipW / 2, cy + kChipH / 2, fg, bg, 1, MC_DATUM);
      }
    }

    // A number setting: its label, "< NN >" and a bar of (max - min) steps.
    void menu_value(TFT_eSprite& s, const char* label, int value, int lo, int hi, bool focused) {
      const ui::Theme& t = ui::theme(ui::Sys::Tetris);
      int y = 2;
      s.fillSprite(t.screen);
      if (focused) ui::text(s, ">", 3, y + 3, t.accent, t.screen, 1, ML_DATUM);
      ui::text(s, label, kRowX, y + 3, focused ? t.accent : t.dim, t.screen, 1, ML_DATUM);
      int cy = y + 10 + kChipH / 2;
      uint16_t arrow = focused ? t.accent : ui::rgb(0x2a5a57);
      ui::text(s, "<", kRowX, cy, value > lo ? arrow : t.screen, t.screen, 1, ML_DATUM);
      char n[4];
      snprintf(n, sizeof(n), "%02d", value);
      ui::text(s, n, kRowX + 22, cy, focused ? t.title : t.fg, t.screen, 2, MC_DATUM);
      ui::text(s, ">", kRowX + 38, cy, value < hi ? arrow : t.screen, t.screen, 1, ML_DATUM);
      // the bar: a 4px step per value above lo, lit up to the value
      int steps = hi - lo, bx = kRowX + 52;
      for (int i = 0; i < steps; i++)
        s.fillRect(bx + i * 6, cy - 4, 4, 8, i < value - lo ? (focused ? t.accent : ui::blend(t.accent, t.screen, 120))
                                                             : ui::rgb(0x1e3d3b));
    }

    // The selected mode's best (TetrisRecords) under "BEST" in the panel.
    int best_drawn_{-1};
    void draw_best(TFT_eSPI& s) {
      int key = (int)selected_mode_;
      if (key == best_drawn_) return;
      best_drawn_ = key;
      char v[16];
      TetrisRecords::format(selected_mode_, TetrisRecords::get().best(selected_mode_), v, sizeof(v));
      s.fillRect(kPanelX + 1, kPanelY + 17, kPanelW - 2, 14, ui::rgb(0x081314));
      ui::text(s, v, kPanelX + 6, kPanelY + 24, TFT_WHITE, ui::rgb(0x081314), 1, ML_DATUM);
    }

    void draw_menu(Context& ctx) {
      draw_best(ctx.screen);
      if (!row_) return;
      static const char* const modes[3] = {"ENDLESS", "150", "40"};
      int m = selected_mode_ == GameMode::L99999 ? 0 : selected_mode_ == GameMode::L150 ? 1 : 2;
      bool f[3] = {focused_ == MenuFocusedItem::MODE, focused_ == MenuFocusedItem::STARTING_LEVEL,
                   focused_ == MenuFocusedItem::GARBAGE_LINES};
      int key[3] = {m * 2 + f[0], selected_level_ * 2 + f[1], selected_garbage_ * 2 + f[2]};
      for (int r = 0; r < 3; r++) {
        if (key[r] == row_key_[r]) continue;
        row_key_[r] = key[r];
        if (r == 0) menu_row(*row_, "MODE (LINES)", modes, m, f[0]);
        else if (r == 1) menu_value(*row_, "STARTING LEVEL", selected_level_, kLevelMin, kLevelMax, f[1]);
        else menu_value(*row_, "GARBAGE LINES", selected_garbage_, kGarbageMin, kGarbageMax, f[2]);
        row_->pushSprite(0, kRowY0 + r * kRowPitch - 2);
      }
    }

    // The header's icon and battery, and the well's falling piece.
    void animate_menu(Context& ctx) {
      uint32_t ms = millis();
      header_.tick(ms, ctx.power.status());
      if (!panel_) return;
      ui::Anim a = ui::anim_at(ms);
      if (a.fall == panel_key_) return;
      panel_key_ = a.fall;
      panel_->fillSprite(ui::rgb(0x081314));
      ui::draw_icon(*panel_, ui::Sys::Tetris, 0, 0, 3, 2, a, ui::rgb(0x081314));
      panel_->pushSprite(kPanelX + (kPanelW - kWell) / 2, kPanelY + kPanelH - kWell - 10);
    }

    // Returns non-null to switch away (back to the game-select screen).
    Scene* tick_menu(Context& ctx) {
      if (menu_dirty_) {
        draw_menu(ctx);
        menu_dirty_ = false;
      }
      animate_menu(ctx);

      input::ButtonState btns = ctx.buttons.get();

      if (btns.A && !prev_.A) {
        enter_countdown(ctx);
        return nullptr;
      }
      if (btns.B && !prev_.B) {
        return make_select_scene();
      }

      auto before = std::make_tuple(focused_, selected_mode_, selected_level_, selected_garbage_);

      if (btns.UP && !prev_.UP) {
        if (focused_ == MenuFocusedItem::STARTING_LEVEL) focused_ = MenuFocusedItem::MODE;
        else if (focused_ == MenuFocusedItem::GARBAGE_LINES) focused_ = MenuFocusedItem::STARTING_LEVEL;

      } else if (btns.DOWN && !prev_.DOWN) {
        if (focused_ == MenuFocusedItem::MODE) focused_ = MenuFocusedItem::STARTING_LEVEL;
        else if (focused_ == MenuFocusedItem::STARTING_LEVEL) focused_ = MenuFocusedItem::GARBAGE_LINES;

      } else {
        // LEFT/RIGHT change the focused setting; held, they repeat
        uint32_t now = millis();
        int d = 0;
        if (key_left_.step(btns.LEFT, now) != ui::KeyRepeat::None) d = -1;
        if (key_right_.step(btns.RIGHT, now) != ui::KeyRepeat::None) d = +1;
        if (d != 0) {
          if (focused_ == MenuFocusedItem::MODE) {
            static const GameMode order[3] = {GameMode::L99999, GameMode::L150, GameMode::L40};
            int m = selected_mode_ == GameMode::L99999 ? 0 : selected_mode_ == GameMode::L150 ? 1 : 2;
            m += d;
            if (m >= 0 && m < 3) selected_mode_ = order[m];
          } else if (focused_ == MenuFocusedItem::STARTING_LEVEL) {
            selected_level_ = constrain(selected_level_ + d, kLevelMin, kLevelMax);
          } else {
            selected_garbage_ = constrain(selected_garbage_ + d, kGarbageMin, kGarbageMax);
          }
        }
      }
      prev_ = btns;

      if (before != std::make_tuple(focused_, selected_mode_, selected_level_, selected_garbage_)) {
        menu_dirty_ = true;
        sound_->sound_cursor();
      }
      return nullptr;
    }

    void enter_countdown(Context& ctx) {
      game_viewport(ctx.screen);
      countdown_started_ = millis();
      countdown_step_drawn_ = -1;
      state_ = State::COUNTDOWN;
    }

    void tick_countdown(Context& ctx) {
      int step = (int)((millis() - countdown_started_) / 700); // 0,1,2 -> 3 == done
      if (step >= 3) { enter_playing(ctx); return; }
      if (step != countdown_step_drawn_) {
        countdown_step_drawn_ = step;
        sound_->sound_countdown();
        const char* s = (step == 0) ? "3" : (step == 1) ? "2" : "1";
        ctx.screen.fillScreen(TFT_BLACK);
        ctx.screen.setTextColor(TFT_WHITE, TFT_BLACK);
        ctx.screen.setTextDatum(MC_DATUM);
        ctx.screen.drawString(s, dp_.menu_sprite_width / 2, dp_.menu_sprite_height / 2, 2);
      }
    }

    void enter_playing(Context& ctx) {
      ctx.screen.fillScreen(TFT_BLACK);
      play_ = new Play(selected_mode_, selected_level_, *sound_, selected_garbage_,
                       ctx.buttons, ctx.screen, dp_);
      play_->begin();
      sound_->start_bgm();
      state_ = State::PLAYING;
    }

    void tick_playing(Context& ctx) {
      play_->render_frame();
      if (!play_->finished()) return;

      sound_->stop_bgm();
      GameResult r = play_->result();
      play_->render_frame();
      vTaskDelay(pdMS_TO_TICKS(5));
      delete play_;
      play_ = nullptr;

      if (r.code == GameResultCode::Cancel) {
        enter_menu(ctx);
        return;
      }
      last_result_ = r;
      new_best_ = TetrisRecords::get().record(r);
      result_drawn_ = false;
      result_ready_at_ = millis() + 500;
      state_ = State::RESULT;
    }

    void tick_result(Context& ctx) {
      if (millis() < result_ready_at_) return;

      if (!result_drawn_) {
        if (last_result_->code == GameResultCode::Clear) sound_->sound_success();
        else if (last_result_->code == GameResultCode::Fail) sound_->sound_fail();
        ctx.screen.fillScreen(TFT_BLACK);
        draw_result(ctx.screen, *last_result_);
        result_drawn_ = true;
        prev_ = ctx.buttons.get();
        return;
      }

      input::ButtonState btns = ctx.buttons.get();
      if (btns.B && !prev_.B) { enter_menu(ctx); return; }
      prev_ = btns;
    }

    void draw_result(TFT_eSPI& screen, const GameResult& result) {
      TFT_eSprite s(&screen);
      if (!s.createSprite(dp_.result_sprite_width, dp_.result_sprite_height)) {
        Serial.println("[tetris] result sprite alloc failed");
        return;
      }

      s.drawRect(0, 0, dp_.result_sprite_width, dp_.result_sprite_height, TFT_WHITE);
      s.fillRect(1, 1, dp_.result_sprite_width - 2, dp_.result_sprite_height - 2, TFT_BLACK);

      s.setTextColor(TFT_WHITE, TFT_BLACK);
      s.setTextDatum(TL_DATUM);
      s.drawString("Score", dp_.result_label_x_in_sprite, dp_.result_score_y_in_sprite, 1);
      s.drawString("Time", dp_.result_label_x_in_sprite, dp_.result_time_y_in_sprite, 1);
      s.drawString("Lines", dp_.result_label_x_in_sprite, dp_.result_lines_y_in_sprite, 1);
      s.drawString("Level", dp_.result_label_x_in_sprite, dp_.result_level_y_in_sprite, 1);
      s.drawString("Tetrises", dp_.result_label_x_in_sprite, dp_.result_tetris_y_in_sprite, 1);
      s.drawString("T-Spins", dp_.result_label_x_in_sprite, dp_.result_tspins_y_in_sprite, 1);
      s.drawString("Max Combos", dp_.result_label_x_in_sprite, dp_.result_maxcombos_y_in_sprite, 1);
      s.drawString("Holds", dp_.result_label_x_in_sprite, dp_.result_holds_y_in_sprite, 1);
      s.drawString("TPM", dp_.result_label_x_in_sprite, dp_.result_tpm_y_in_sprite, 1);
      s.drawString("LPM", dp_.result_label_x_in_sprite, dp_.result_lpm_y_in_sprite, 1);

      std::string code_str = result.code == GameResultCode::Clear ? "Clear!!" : result.code == GameResultCode::Fail ? "Fail..." : "Canceled";
      uint16_t result_color = result.code == GameResultCode::Clear ? TFT_GREEN : result.code == GameResultCode::Fail ? TFT_ORANGE : TFT_WHITE;

      if (new_best_) { code_str += "  NEW BEST!"; result_color = TFT_YELLOW; }
      s.setTextColor(result_color, TFT_BLACK);
      s.setTextDatum(TC_DATUM);
      s.drawString(code_str.c_str(), dp_.result_sprite_width / 2, dp_.result_result_y_in_sprite, 1);

      s.setTextColor(TFT_WHITE, TFT_BLACK);
      s.setTextDatum(TR_DATUM);
      s.drawString(std::to_string(result.score).c_str(), dp_.result_value_x_right_in_sprite, dp_.result_score_y_in_sprite, 1);

      int hours = result.elapsed_ms / (1000 * 60 * 60);
      int minutes = result.elapsed_ms / (1000 * 60);
      int seconds = (result.elapsed_ms / 1000) % 60;
      int centis = (result.elapsed_ms % 1000) / 10;
      char time[12];
      snprintf(time, sizeof(time), "%02d:%02d:%02d:%02d", hours, minutes, seconds, centis);
      s.drawString(time, dp_.result_value_x_right_in_sprite, dp_.result_time_y_in_sprite, 1);

      s.drawString(std::to_string(result.removed_lines).c_str(), dp_.result_value_x_right_in_sprite, dp_.result_lines_y_in_sprite, 1);
      s.drawString(std::to_string(result.level_at_last).c_str(), dp_.result_value_x_right_in_sprite, dp_.result_level_y_in_sprite, 1);
      s.drawString(std::to_string(result.tetris_count).c_str(), dp_.result_value_x_right_in_sprite, dp_.result_tetris_y_in_sprite, 1);
      s.drawString(std::to_string(result.tspins).c_str(), dp_.result_value_x_right_in_sprite, dp_.result_tspins_y_in_sprite, 1);
      s.drawString(std::to_string(result.max_combos).c_str(), dp_.result_value_x_right_in_sprite, dp_.result_maxcombos_y_in_sprite, 1);
      s.drawString(std::to_string(result.holds).c_str(), dp_.result_value_x_right_in_sprite, dp_.result_holds_y_in_sprite, 1);

      char tpm_str[6];
      char lpm_str[6];
      snprintf(tpm_str, sizeof(tpm_str), "%.1f", result.tpm);
      snprintf(lpm_str, sizeof(lpm_str), "%.1f", result.lpm);
      s.drawString(tpm_str, dp_.result_value_x_right_in_sprite, dp_.result_tpm_y_in_sprite, 1);
      s.drawString(lpm_str, dp_.result_value_x_right_in_sprite, dp_.result_lpm_y_in_sprite, 1);

      s.setTextColor(TFT_GREEN, TFT_BLACK);
      s.setTextDatum(TC_DATUM);
      s.drawString("Press B for menu", dp_.result_sprite_width / 2, dp_.result_msg_y_in_sprite, 1);

      s.pushSprite(dp_.result_sprite_x, dp_.result_sprite_y);
      s.deleteSprite();
    }

};

} // namespace tetris
} // namespace yomogame
