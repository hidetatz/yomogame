#pragma once

// LIGHTS: a square of lamps; A on one switches it and the four next to it
// (up, down, left, right). Switch them all off. Sizes 3x3 to 10x10; the
// clock starts at the first press, and the best time of each size is kept
// in NVS ("lights"). B takes back the last press (the clock runs on).
// START pauses, the lamps hidden.
//
// A puzzle is made by pressing lamps at random on a dark board, so it can
// always be solved. Drawn from the shell's task, in the look of the other
// built-in games.

#include <Arduino.h>
#include <Preferences.h>
#include <TFT_eSPI.h>

#include <audio.h>
#include <input.h>

#include "../board.h"
#include "../battery_badge.h"
#include "../menu_ui.h"
#include "../pixel_text.h"
#include "../scene.h"
#include "../screen_area.h"
#include "../tetris/tetris_sound.h"

namespace yomogame {
namespace lights {

namespace colors {
constexpr uint16_t kBg      = ui::rgb(0x120f08);   // the theme's screen
constexpr uint16_t kBoardBg = ui::rgb(0x0a0805);
constexpr uint16_t kOff     = ui::rgb(0x2a2314);   // a dark lamp
constexpr uint16_t kOffRim  = ui::rgb(0x3a3120);
constexpr uint16_t kOn      = ui::rgb(0xffc83d);   // a lit one
constexpr uint16_t kOnRim   = ui::rgb(0xff9a3d);
constexpr uint16_t kShine   = ui::rgb(0xfff3d1);
constexpr uint16_t kAccent  = ui::rgb(0xffc83d);
constexpr uint16_t kLabel   = ui::rgb(0xa8996f);   // the theme's dim
constexpr uint16_t kTitle   = ui::rgb(0xfff3d1);
}  // namespace colors

constexpr int kMinN = 3, kMaxN = 10, kSizes = kMaxN - kMinN + 1;

// The best time of each size in ms (0: none yet), kept in NVS ("lights").
class Records {
  public:
    static Records& get() { static Records r; return r; }

    uint32_t best(int n) { load(); return vals_[n - kMinN]; }

    bool record(int n, uint32_t ms) {
      load();
      uint32_t& v = vals_[n - kMinN];
      if (v != 0 && ms >= v) return false;
      v = ms;
      Preferences p;
      char key[8];
      snprintf(key, sizeof(key), "best_%d", n);
      if (p.begin("lights", false)) { p.putUInt(key, ms); p.end(); }
      return true;
    }

    // "1:23.45" ("---" for none)
    static void format(uint32_t ms, char* out, size_t n) {
      if (!ms) { snprintf(out, n, "---"); return; }
      snprintf(out, n, "%u:%02u.%02u", (unsigned)(ms / 60000), (unsigned)(ms / 1000 % 60), (unsigned)(ms % 1000 / 10));
    }

  private:
    uint32_t vals_[kSizes]{};
    bool loaded_{false};

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("lights", true)) return;
      for (int n = kMinN; n <= kMaxN; n++) {
        char key[8];
        snprintf(key, sizeof(key), "best_%d", n);
        vals_[n - kMinN] = p.getUInt(key, 0);
      }
      p.end();
    }
};

// The lamps, by cell (row * n + col).
struct Board {
  int n{5};
  bool lit[kMaxN * kMaxN]{};

  void press(int r, int c) {
    static const int8_t d[5][2] = {{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (auto& e : d) {
      int rr = r + e[0], cc = c + e[1];
      if (rr >= 0 && rr < n && cc >= 0 && cc < n) lit[rr * n + cc] = !lit[rr * n + cc];
    }
  }

  int count() const {
    int k = 0;
    for (int i = 0; i < n * n; i++) k += lit[i];
    return k;
  }

  // Dark, then each lamp pressed or not at random (so it can be solved);
  // again if that left too few lit to be a puzzle.
  void shuffle(int size) {
    n = size;
    do {
      memset(lit, 0, sizeof(lit));
      for (int r = 0; r < n; r++)
        for (int c = 0; c < n; c++)
          if (esp_random() & 1) press(r, c);
    } while (count() < n);
  }
};

class LightsScene : public Scene {
  public:
    void enter(Context& ctx) override {
      sound_ = new Sound(ctx.audio);
      sound_->begin();
      enter_menu(ctx);
    }

    Scene* tick(Context& ctx) override {
      switch (state_) {
        case State::MENU:    if (Scene* s = tick_menu(ctx)) return s; break;
        case State::PLAYING: tick_playing(ctx); break;
        case State::PAUSED:  tick_paused(ctx);  break;
        case State::RESULT:  tick_result(ctx);  break;
      }
      return this;
    }

    void exit(Context& ctx) override {
      free_sprite(board_spr_);
      free_sprite(num_spr_);
      free_sprite(modal_);
      free_sprite(icon_);
      ctx.audio.set_source(nullptr, nullptr);
      vTaskDelay(pdMS_TO_TICKS(30));   // the audio task may be in Sound's fill() a moment more
      delete sound_; sound_ = nullptr;
      screen_area::use(ctx.screen);
    }

    bool shell_draws_battery() override { return state_ != State::MENU; }
    uint16_t overlay_bg() override { return colors::kBg; }

  private:
    enum class State { MENU, PLAYING, PAUSED, RESULT };
    State state_{State::MENU};
    Sound* sound_{nullptr};
    input::ButtonState prev_{};

    static void free_sprite(TFT_eSprite*& s) {
      if (s) { s->deleteSprite(); delete s; s = nullptr; }
    }

    static TFT_eSprite* make_sprite(TFT_eSPI& s, int w, int h) {
      TFT_eSprite* p = new TFT_eSprite(&s);
      if (!p->createSprite(w, h)) { delete p; return nullptr; }
      return p;
    }

    static bool pressed(bool now, bool before) { return now && !before; }

    struct Repeat {
      bool held{false};
      uint32_t next{0};
      bool step(bool down, uint32_t now) {
        if (!down) { held = false; return false; }
        if (!held) { held = true; next = now + 220; return true; }
        if ((int32_t)(now - next) < 0) return false;
        next = now + 90;
        return true;
      }
    };

    /* ---- setup screen: the size, its best time, START (MERGE's look) ---- */

    static constexpr int kIcon = 96;
    static constexpr int kIconX = 34, kIconY = 76;
    static constexpr int kInfoX = 160;
    static constexpr int kInfoW = SCREEN_W - 8 - kInfoX;

    static inline int size_ = 5;
    ui::Header header_;
    ui::KeyRepeat key_left_, key_right_;
    TFT_eSprite* icon_{nullptr};
    int icon_key_{-1};
    bool menu_dirty_{true};

    void enter_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Lights);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Lights, nullptr);
      ui::text(s, "SIZE", kInfoX, 52, t.dim, t.screen, 1, TL_DATUM);
      ui::text(s, "BEST", kInfoX, 110, t.dim, t.screen, 1, TL_DATUM);
      s.fillRect(kInfoX, 156, 84, 26, t.accent);
      ui::text(s, "START", kInfoX + 42, 169, t.screen, t.accent, 2, MC_DATUM);
      ui::key_hints(s, 231, t.dim, t.screen, t.key_a, "START", t.key_b, "BACK");
      if (!icon_) icon_ = make_sprite(s, kIcon, kIcon);
      icon_key_ = -1;
      menu_dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    void draw_menu(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Lights);
      // "< 5 x 5 >": the arrows dim at the ends
      s.fillRect(kInfoX, 64, kInfoW, 26, t.screen);
      char v[16];
      snprintf(v, sizeof(v), "%d x %d", size_, size_);
      ui::text(s, "<", kInfoX, 77, size_ > kMinN ? t.accent : t.card_bg, t.screen, 2, ML_DATUM);
      ui::text(s, v, kInfoX + 56, 77, TFT_WHITE, t.screen, 2, MC_DATUM);
      ui::text(s, ">", kInfoX + 112, 77, size_ < kMaxN ? t.accent : t.card_bg, t.screen, 2, MR_DATUM);
      s.fillRect(kInfoX, 122, kInfoW, 18, t.screen);
      Records::format(Records::get().best(size_), v, sizeof(v));
      ui::text(s, v, kInfoX, 122, TFT_WHITE, t.screen, 2, TL_DATUM);
    }

    Scene* tick_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      if (menu_dirty_) { draw_menu(s); menu_dirty_ = false; }
      uint32_t ms = millis();
      header_.tick(ms, ctx.power.status());
      if (icon_) {
        ui::Anim a = ui::anim_at(ms);
        if (a.fall != icon_key_) {
          icon_key_ = a.fall;
          const ui::Theme& t = ui::theme(ui::Sys::Lights);
          icon_->fillSprite(t.screen);
          ui::draw_icon(*icon_, ui::Sys::Lights, 0, 0, 2, 1, a, t.screen);
          icon_->pushSprite(kIconX, kIconY);
        }
      }
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.A, p.A)) { sound_->sound_cursor(); start_game(ctx); return nullptr; }
      if (pressed(b.B, p.B)) return make_select_scene();
      int d = 0;
      if (key_left_.step(b.LEFT, ms) != ui::KeyRepeat::None) d = -1;
      if (key_right_.step(b.RIGHT, ms) != ui::KeyRepeat::None) d = +1;
      int to = size_ + d;
      if (d && to >= kMinN && to <= kMaxN) {
        size_ = to;
        sound_->sound_cursor();
        menu_dirty_ = true;
      }
      return nullptr;
    }

    /* ---- the game ---- */

    static constexpr int kArea = 212;                      // the board's room
    static constexpr int kBoardY = (SCREEN_H - kArea) / 2;
    static constexpr int kSideX = 6 + kArea + 8;           // the side column
    static constexpr int kSideW = kGameBatteryX - 2 - kSideX;
    static constexpr int kNumH = 10;
    static_assert(kSideW >= 40, "the side column too narrow for the time");

    Board board_;
    int cell_{0}, board_w_{0}, board_x_{0}, board_y_{0};
    int cx_{0}, cy_{0};
    int moves_{0};
    static constexpr int kHist = 512;   // the presses B can take back, newest last
    uint16_t hist_[kHist];
    int hist_n_{0};
    uint32_t started_{0};       // 0: not yet (the first press starts the clock)
    uint32_t paused_at_{0};
    uint32_t shown_secs_{0xffffffff};
    Repeat key_[4];
    TFT_eSprite* board_spr_{nullptr};
    TFT_eSprite* num_spr_{nullptr};
    TFT_eSprite* modal_{nullptr};
    int pause_sel_{0};
    uint32_t time_ms_{0};
    bool new_best_{false};
    uint32_t result_at_{0};
    bool result_drawn_{false};

    void start_game(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      board_.shuffle(size_);
      cell_ = min(44, kArea / size_);
      board_w_ = cell_ * size_;
      board_x_ = 6 + (kArea - board_w_) / 2;
      board_y_ = kBoardY + (kArea - board_w_) / 2;
      cx_ = cy_ = size_ / 2;
      moves_ = 0;
      hist_n_ = 0;
      started_ = 0;
      free_sprite(board_spr_);
      board_spr_ = make_sprite(s, board_w_, board_w_);
      if (!num_spr_) num_spr_ = make_sprite(s, kSideW, kNumH);
      screen_area::use(s);
      s.fillScreen(colors::kBg);
      s.drawRect(board_x_ - 3, board_y_ - 3, board_w_ + 6, board_w_ + 6, colors::kAccent);
      char v[16];
      snprintf(v, sizeof(v), "%d x %d", size_, size_);
      ui::text(s, v, kSideX, kBoardY + 4, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "TIME", kSideX, kBoardY + 26, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "MOVES", kSideX, kBoardY + 62, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "BEST", kSideX, kBoardY + 98, colors::kLabel, colors::kBg, 1, TL_DATUM);
      uint32_t best = Records::get().best(size_);
      if (best) snprintf(v, sizeof(v), "%u:%02u", (unsigned)(best / 60000), (unsigned)(best / 1000 % 60));
      else snprintf(v, sizeof(v), "---");
      draw_digits_at(s, v, kBoardY + 110);
      ui::text(s, "A", kSideX, kBoardY + kArea - 42, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "FLIP", kSideX + 9, kBoardY + kArea - 42, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "B", kSideX, kBoardY + kArea - 30, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "UNDO", kSideX + 9, kBoardY + kArea - 30, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "START", kSideX, kBoardY + kArea - 18, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "PAUSE", kSideX, kBoardY + kArea - 8, colors::kLabel, colors::kBg, 1, TL_DATUM);
      draw_board(s);
      shown_secs_ = 0xffffffff;
      draw_time(s);
      draw_value(s, moves_, kBoardY + 74);
      for (auto& k : key_) k = Repeat();
      prev_ = ctx.buttons.get();
      state_ = State::PLAYING;
    }

    uint32_t elapsed() const { return started_ ? millis() - started_ : 0; }

    void draw_digits_at(TFT_eSPI& s, const char* buf, int y) {
      if (!num_spr_) return;
      num_spr_->fillSprite(colors::kBg);
      pixel_text::draw(*num_spr_, kStatFont, buf, 0, 0, TFT_WHITE, colors::kBg);
      num_spr_->pushSprite(kSideX, y);
    }

    void draw_value(TFT_eSPI& s, uint32_t v, int y) {
      char buf[12];
      snprintf(buf, sizeof(buf), "%u", (unsigned)v);
      draw_digits_at(s, buf, y);
    }

    void draw_time(TFT_eSPI& s) {
      uint32_t secs = elapsed() / 1000;
      if (secs == shown_secs_) return;
      shown_secs_ = secs;
      char buf[12];
      snprintf(buf, sizeof(buf), "%u:%02u", (unsigned)(secs / 60), (unsigned)(secs % 60));
      draw_digits_at(s, buf, kBoardY + 38);
    }

    // One lamp in its cell: lit (with a glow at full and a shine), dark,
    // or between (glow 0..256: a lamp switching).
    void draw_lamp(TFT_eSprite& g, int x, int y, int glow) {
      int m = max(2, cell_ / 10), w = cell_ - 2 * m, rad = max(2, cell_ / 6);
      uint16_t body = ui::blend(colors::kOn, colors::kOff, glow);
      uint16_t rim = ui::blend(colors::kOnRim, colors::kOffRim, glow);
      g.fillRoundRect(x + m, y + m, w, w, rad, rim);
      g.fillRoundRect(x + m + 1, y + m + 1, w - 2, w - 2, rad - 1, body);
      if (glow > 128) {
        int sw = max(2, w / 3), sh = max(1, w / 6);
        g.fillRoundRect(x + m + w / 5, y + m + w / 6, sw, sh, sh / 2, ui::blend(colors::kShine, body, (glow - 128) * 2));
      }
    }

    // glow_of: cells switching (glow given), others as they are; hidden:
    // dark and no cursor (the pause).
    void draw_board(TFT_eSPI& s, const int* glow_of = nullptr, bool hidden = false) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      g.fillSprite(colors::kBoardBg);
      int n = board_.n;
      for (int i = 0; i < n * n; i++) {
        int glow = hidden ? 0 : glow_of && glow_of[i] >= 0 ? glow_of[i] : board_.lit[i] ? 256 : 0;
        draw_lamp(g, (i % n) * cell_, (i / n) * cell_, glow);
      }
      if (!hidden) {
        int x = cx_ * cell_, y = cy_ * cell_;
        g.drawRect(x, y, cell_, cell_, TFT_WHITE);
        g.drawRect(x + 1, y + 1, cell_ - 2, cell_ - 2, TFT_WHITE);
      }
      g.pushSprite(board_x_, board_y_);
    }

    // The press at the cursor: its cross switching over ~90ms.
    void press(TFT_eSPI& s) {
      int n = board_.n;
      bool before[kMaxN * kMaxN];
      memcpy(before, board_.lit, sizeof(before));
      board_.press(cy_, cx_);
      int glow[kMaxN * kMaxN];
      const uint32_t kMs = 90;
      uint32_t t0 = millis();
      for (;;) {
        uint32_t t = millis() - t0;
        if (t >= kMs) break;
        int f = (int)(t * 256 / kMs);
        for (int i = 0; i < n * n; i++)
          glow[i] = before[i] == board_.lit[i] ? -1 : board_.lit[i] ? f : 256 - f;
        draw_board(s, glow);
      }
      draw_board(s);
    }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      draw_time(s);
      if (pressed(b.START, p.START)) { open_pause(s); return; }
      uint32_t now = millis();
      int n = board_.n, dx = 0, dy = 0;
      if (key_[0].step(b.UP, now)) dy = -1;
      if (key_[1].step(b.DOWN, now)) dy = 1;
      if (key_[2].step(b.LEFT, now)) dx = -1;
      if (key_[3].step(b.RIGHT, now)) dx = 1;
      int nx = constrain(cx_ + dx, 0, n - 1), ny = constrain(cy_ + dy, 0, n - 1);
      if (nx != cx_ || ny != cy_) { cx_ = nx; cy_ = ny; draw_board(s); }
      if (pressed(b.B, p.B)) {
        // the last press again (which undoes it), the cursor taken there
        if (hist_n_ == 0) return;
        int cell = hist_[--hist_n_];
        cx_ = cell % n; cy_ = cell / n;
        moves_--;
        sound_->sound_cancel();
        press(s);
        draw_value(s, moves_, kBoardY + 74);
        return;
      }
      if (!pressed(b.A, p.A)) return;
      if (!started_) started_ = millis();
      moves_++;
      if (hist_n_ == kHist) { memmove(hist_, hist_ + 1, (kHist - 1) * sizeof(hist_[0])); hist_n_--; }
      hist_[hist_n_++] = cy_ * n + cx_;
      sound_->sound_cursor();
      press(s);
      draw_value(s, moves_, kBoardY + 74);
      draw_time(s);
      if (board_.count() == 0) {
        time_ms_ = elapsed();
        new_best_ = Records::get().record(size_, time_ms_);
        result_at_ = millis() + 400;
        result_drawn_ = false;
        state_ = State::RESULT;
      }
    }

    /* ---- pause and result ---- */

    static constexpr int kPauseW = 120, kPauseH = 100;
    static constexpr int kResultW = 180, kResultH = 124;

    bool modal(TFT_eSPI& s, int w, int h) {
      if (modal_ && (modal_->width() != w || modal_->height() != h)) free_sprite(modal_);
      if (!modal_) modal_ = make_sprite(s, w, h);
      if (!modal_) return false;
      modal_->fillSprite(colors::kBg);
      modal_->drawRect(0, 0, w, h, colors::kAccent);
      return true;
    }

    void push_modal() {
      modal_->pushSprite(6 + (kArea - modal_->width()) / 2, kBoardY + (kArea - modal_->height()) / 2);
    }

    void open_pause(TFT_eSPI& s) {
      sound_->sound_pause();
      paused_at_ = millis();
      pause_sel_ = 0;
      draw_board(s, nullptr, true);   // the lamps hidden: no planning on a stopped clock
      draw_pause(s);
      state_ = State::PAUSED;
    }

    void draw_pause(TFT_eSPI& s) {
      if (!modal(s, kPauseW, kPauseH)) return;
      TFT_eSprite& g = *modal_;
      g.setTextSize(2);
      g.setTextDatum(TC_DATUM);
      g.setTextColor(colors::kTitle, colors::kBg);
      g.drawString("PAUSE", kPauseW / 2, 14, 1);
      g.setTextSize(1);
      static const char* const kItems[3] = {"RESUME", "RESTART", "QUIT TO MENU"};
      g.setTextDatum(TL_DATUM);
      for (int i = 0; i < 3; i++) {
        bool on = i == pause_sel_;
        int y = 46 + i * 18;
        g.setTextColor(on ? colors::kAccent : colors::kLabel, colors::kBg);
        if (on) g.drawString(">", 14, y, 1);
        g.drawString(kItems[i], 24, y, 1);
      }
      push_modal();
    }

    void tick_paused(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      int d = pressed(b.DOWN, p.DOWN) - pressed(b.UP, p.UP);
      if (d) {
        sound_->sound_cursor();
        pause_sel_ = (pause_sel_ + d + 3) % 3;
        draw_pause(s);
      }
      int chosen = (pressed(b.B, p.B) || pressed(b.START, p.START)) ? 0 : pressed(b.A, p.A) ? pause_sel_ : -1;
      if (chosen == 0) {
        sound_->sound_resume();
        if (started_) started_ += millis() - paused_at_;   // the pause doesn't count
        s.fillRect(6, kBoardY, kArea, kArea, colors::kBg);  // the modal off
        s.drawRect(board_x_ - 3, board_y_ - 3, board_w_ + 6, board_w_ + 6, colors::kAccent);
        draw_board(s);
        for (auto& k : key_) k = Repeat();
        state_ = State::PLAYING;
      } else if (chosen == 1) {
        sound_->sound_cancel();
        start_game(ctx);
      } else if (chosen == 2) {
        sound_->sound_cancel();
        enter_menu(ctx);
      }
    }

    void draw_result(TFT_eSPI& s) {
      if (!modal(s, kResultW, kResultH)) return;
      TFT_eSprite& g = *modal_;
      g.setTextSize(2);
      g.setTextDatum(TC_DATUM);
      g.setTextColor(colors::kAccent, colors::kBg);
      g.drawString("CLEAR!", kResultW / 2, 10, 1);
      g.setTextSize(1);
      char v[3][16];
      Records::format(time_ms_, v[0], 16);
      snprintf(v[1], 16, "%d", moves_);
      Records::format(Records::get().best(size_), v[2], 16);
      static const char* const kLabels[3] = {"TIME", "MOVES", "BEST"};
      for (int i = 0; i < 3; i++) {
        int y = 36 + i * 16;
        g.setTextDatum(TL_DATUM);
        g.setTextColor(colors::kLabel, colors::kBg);
        g.drawString(kLabels[i], 16, y, 1);
        g.setTextDatum(TR_DATUM);
        g.setTextColor(TFT_WHITE, colors::kBg);
        g.drawString(v[i], kResultW - 16, y, 1);
      }
      if (new_best_) {
        g.setTextDatum(TR_DATUM);
        g.setTextColor(colors::kTitle, colors::kBg);
        g.drawString("NEW BEST!", kResultW - 16, 36 + 3 * 16 + 2, 1);
      }
      struct { const char* text; bool key; } parts[] = {
        {"A", true}, {" RETRY   ", false}, {"B", true}, {" MENU", false}};
      int w = 0;
      for (auto& p : parts) w += g.textWidth(p.text, 1);
      int x = (kResultW - w) / 2;
      g.setTextDatum(TL_DATUM);
      for (auto& p : parts) {
        g.setTextColor(p.key ? colors::kAccent : colors::kLabel, colors::kBg);
        g.drawString(p.text, x, kResultH - 16, 1);
        x += g.textWidth(p.text, 1);
      }
      push_modal();
    }

    void tick_result(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if ((int32_t)(millis() - result_at_) < 0) return;
      if (!result_drawn_) {
        result_drawn_ = true;
        sound_->sound_success();
        draw_result(s);
        return;
      }
      if (pressed(b.A, p.A)) { sound_->sound_cursor(); start_game(ctx); }
      else if (pressed(b.B, p.B)) { sound_->sound_cancel(); enter_menu(ctx); }
    }
};

}  // namespace lights
}  // namespace yomogame
