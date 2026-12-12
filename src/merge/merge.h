#pragma once

// MERGE: a 4x4 board of numbered tiles. The D-pad slides them all one way;
// two of a number that meet become one of twice it, scoring its value. A
// 2 (sometimes a 4) comes in after each move; the game ends when no move is
// left. B takes back moves (as many as were made), START pauses.
//
// The setup screen is the best score and START. Drawn from the shell's task,
// in the look of the other built-in games.

#include <Arduino.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <vector>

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
namespace merge {

namespace colors {
constexpr uint16_t kBg      = ui::rgb(0x0d1220);   // the theme's screen
constexpr uint16_t kBoardBg = ui::rgb(0x0a0e18);
constexpr uint16_t kCell    = ui::rgb(0x161d30);   // an empty cell
constexpr uint16_t kAccent  = ui::rgb(0x5b8cff);
constexpr uint16_t kLabel   = ui::rgb(0x8494bd);   // the theme's dim
constexpr uint16_t kTitle   = ui::rgb(0xe2eaff);
constexpr uint16_t kFail    = ui::rgb(0xff8aa0);

// A tile's color by its power of two (2 = 1): muted slate to deep, vivid
// colors as it grows, each dark enough for white digits.
inline uint16_t tile(int power) {
  static const uint32_t kHex[] = {
    0x55627e, 0x4f6a9e, 0x3f73c9, 0x2f86c4, 0x1f9a8f, 0x2f9a4c, 0x7a8f1a,
    0x9a7a10, 0xb8620c, 0xc4441a, 0xc6302e, 0xb02a63, 0x8e35b8,
  };
  constexpr int n = sizeof(kHex) / sizeof(kHex[0]);
  return ui::rgb(kHex[min(power, n) - 1]);
}

inline uint16_t tile_text(int) { return TFT_WHITE; }
}  // namespace colors

constexpr int kN = 4;

// The board: each cell a power of two (0 empty, 1 = 2, 2 = 4 ...).
struct Board {
  uint8_t cell[kN][kN]{};

  // Where each tile went on a move (for drawing it moving).
  struct Move { uint8_t r0, c0, r1, c1, power; };

  // Slides every tile toward dir (0 up, 1 down, 2 left, 3 right), merging
  // pairs that meet (each tile once a move). Adds the merged tiles' values
  // to score; the tiles' moves into moves (if given, up to 16). true if
  // anything moved.
  bool slide(int dir, uint32_t& score, Move* moves = nullptr, int* nmoves = nullptr) {
    bool changed = false;
    int nm = 0;
    uint8_t out[kN][kN]{};
    for (int line = 0; line < kN; line++) {
      // the line's cells from the wall it slides to
      int rr[kN], cc[kN];
      for (int k = 0; k < kN; k++) {
        switch (dir) {
          case 0: rr[k] = k;          cc[k] = line;       break;
          case 1: rr[k] = kN - 1 - k; cc[k] = line;       break;
          case 2: rr[k] = line;       cc[k] = k;          break;
          default: rr[k] = line;      cc[k] = kN - 1 - k; break;
        }
      }
      int to = -1;              // the last cell filled in out
      bool merged_last = false;
      for (int k = 0; k < kN; k++) {
        uint8_t v = cell[rr[k]][cc[k]];
        if (!v) continue;
        if (to >= 0 && !merged_last && out[rr[to]][cc[to]] == v) {
          out[rr[to]][cc[to]] = v + 1;
          score += 1u << (v + 1);
          merged_last = true;
        } else {
          to++;
          out[rr[to]][cc[to]] = v;
          merged_last = false;
        }
        if (moves) moves[nm] = {(uint8_t)rr[k], (uint8_t)cc[k], (uint8_t)rr[to], (uint8_t)cc[to], v};
        nm++;
        if (to != k) changed = true;
      }
      for (int k = 0; k < kN; k++)
        if (out[rr[k]][cc[k]] != cell[rr[k]][cc[k]]) changed = true;
    }
    if (nmoves) *nmoves = nm;
    if (changed) memcpy(cell, out, sizeof(cell));
    return changed;
  }

  // A 2 (one time in ten a 4) in an empty cell; false if none is.
  bool spawn(int* r_out = nullptr, int* c_out = nullptr) {
    int empty[kN * kN], n = 0;
    for (int r = 0; r < kN; r++)
      for (int c = 0; c < kN; c++)
        if (!cell[r][c]) empty[n++] = r * kN + c;
    if (!n) return false;
    int e = empty[esp_random() % n];
    cell[e / kN][e % kN] = esp_random() % 10 == 0 ? 2 : 1;
    if (r_out) *r_out = e / kN;
    if (c_out) *c_out = e % kN;
    return true;
  }

  bool can_move() const {
    for (int r = 0; r < kN; r++)
      for (int c = 0; c < kN; c++) {
        if (!cell[r][c]) return true;
        if (c + 1 < kN && cell[r][c] == cell[r][c + 1]) return true;
        if (r + 1 < kN && cell[r][c] == cell[r + 1][c]) return true;
      }
    return false;
  }

  int max_power() const {
    int m = 0;
    for (auto& row : cell)
      for (uint8_t v : row) m = max(m, (int)v);
    return m;
  }
};

// The best score, kept in NVS ("merge").
class Records {
  public:
    static Records& get() { static Records r; return r; }

    uint32_t best() { load(); return best_; }

    bool record(uint32_t score) {
      load();
      if (score <= best_) return false;
      best_ = score;
      Preferences p;
      if (p.begin("merge", false)) { p.putUInt("best", score); p.end(); }
      return true;
    }

  private:
    uint32_t best_{0};
    bool loaded_{false};

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("merge", true)) return;
      best_ = p.getUInt("best", 0);
      p.end();
    }
};

class MergeScene : public Scene {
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

    /* ---- setup screen: the best score and START ---- */

    static constexpr int kIcon = 96;
    static constexpr int kIconX = 34, kIconY = 76;
    static constexpr int kInfoX = 160;   // the best and START, left edge
    ui::Header header_;
    TFT_eSprite* icon_{nullptr};
    int icon_key_{-1};

    void enter_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Merge);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Merge, nullptr);
      ui::text(s, "BEST", kInfoX, 86, t.dim, t.screen, 1, TL_DATUM);
      char v[12];
      snprintf(v, sizeof(v), "%u", (unsigned)Records::get().best());
      ui::text(s, v, kInfoX, 100, TFT_WHITE, t.screen, 3, TL_DATUM);
      // START: a chip in the accent
      s.fillRect(kInfoX, 140, 84, 26, t.accent);
      ui::text(s, "START", kInfoX + 42, 153, t.screen, t.accent, 2, MC_DATUM);
      ui::key_hints(s, 231, t.dim, t.screen, t.key_a, "START", t.key_b, "BACK");
      if (!icon_) icon_ = make_sprite(s, kIcon, kIcon);
      icon_key_ = -1;
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    Scene* tick_menu(Context& ctx) {
      uint32_t ms = millis();
      header_.tick(ms, ctx.power.status());
      if (icon_) {
        ui::Anim a = ui::anim_at(ms);
        if (a.fall != icon_key_) {
          icon_key_ = a.fall;
          const ui::Theme& t = ui::theme(ui::Sys::Merge);
          icon_->fillSprite(t.screen);
          ui::draw_icon(*icon_, ui::Sys::Merge, 0, 0, 2, 1, a, t.screen);
          icon_->pushSprite(kIconX, kIconY);
        }
      }
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.A, p.A)) { sound_->sound_cursor(); start_game(ctx); return nullptr; }
      if (pressed(b.B, p.B)) return make_select_scene();
      return nullptr;
    }

    /* ---- the game ---- */

    static constexpr int kTile = 46, kGap = 4;
    static constexpr int kBoardW = kN * kTile + (kN + 1) * kGap;   // 204
    static constexpr int kBoardX = 6, kBoardY = (SCREEN_H - kBoardW) / 2;
    static constexpr int kSideX = kBoardX + kBoardW + 8;             // the scores' column
    static constexpr int kSideW = kGameBatteryX - 2 - kSideX;
    static constexpr int kNumH = 10;
    static_assert(kSideW >= 42, "the scores' column too narrow for 6 digits");

    Board board_;
    uint32_t score_{0};
    struct Snapshot { Board board; uint32_t score; };
    std::vector<Snapshot> history_;
    TFT_eSprite* board_spr_{nullptr};
    TFT_eSprite* num_spr_{nullptr};
    TFT_eSprite* modal_{nullptr};
    int pause_sel_{0};
    bool new_best_{false};
    uint32_t result_at_{0};
    bool result_drawn_{false};

    void start_game(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      board_ = Board();
      board_.spawn();
      board_.spawn();
      score_ = 0;
      history_.clear();
      if (!board_spr_) board_spr_ = make_sprite(s, kBoardW, kBoardW);
      if (!num_spr_) num_spr_ = make_sprite(s, kSideW, kNumH);
      screen_area::use(s);
      s.fillScreen(colors::kBg);
      ui::text(s, "SCORE", kSideX, kBoardY + 4, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "BEST", kSideX, kBoardY + 40, colors::kLabel, colors::kBg, 1, TL_DATUM);
      // the keys, at the column's foot
      ui::text(s, "B", kSideX, kBoardY + kBoardW - 30, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "UNDO", kSideX + 9, kBoardY + kBoardW - 30, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "START", kSideX, kBoardY + kBoardW - 18, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "PAUSE", kSideX, kBoardY + kBoardW - 8, colors::kLabel, colors::kBg, 1, TL_DATUM);
      draw_board(s);
      draw_scores(s);
      prev_ = ctx.buttons.get();
      state_ = State::PLAYING;
    }

    void draw_value(TFT_eSPI& s, uint32_t v, int y) {
      if (!num_spr_) return;
      char buf[12];
      snprintf(buf, sizeof(buf), "%u", (unsigned)v);
      num_spr_->fillSprite(colors::kBg);
      pixel_text::draw(*num_spr_, kStatFont, buf, 0, 0, TFT_WHITE, colors::kBg);
      num_spr_->pushSprite(kSideX, y);
    }

    void draw_scores(TFT_eSPI& s) {
      draw_value(s, score_, kBoardY + 16);
      draw_value(s, max(score_, Records::get().best()), kBoardY + 52);
    }

    static int cell_x(float c) { return kGap + (int)(c * (kTile + kGap)); }

    // One tile at (x, y) in the board's sprite, size grown by `grow` px a side.
    void draw_tile(TFT_eSprite& g, int x, int y, int power, int grow = 0) {
      g.fillRoundRect(x - grow, y - grow, kTile + 2 * grow, kTile + 2 * grow, 4, colors::tile(power));
      char num[8];
      snprintf(num, sizeof(num), "%u", 1u << power);
      draw_big_digits(g, num, x + kTile / 2, y + kTile / 2, colors::tile_text(power));
    }

    // Digits in the built-in 5x7 face (the setup screen's, at 3x), centered
    // on (cx, cy): always 3x tall, narrower as they get more so they fit a
    // tile (3x wide up to 2, 2x for 3, closer together for 4, 1x past that).
    static void draw_big_digits(TFT_eSprite& g, const char* s, int cx, int cy, uint16_t color) {
      int n = strlen(s);
      int sx = n <= 2 ? 3 : n <= 4 ? 2 : 1, sy = 3;
      int gap = n <= 2 ? 3 : n == 3 ? 2 : 1;
      int adv = 5 * sx + gap, w = n * adv - gap, h = 7 * sy;
      int x0 = cx - w / 2, y0 = cy - h / 2;
      for (int i = 0; i < n; i++) {
        const unsigned char* glyph = &::font[(unsigned char)s[i] * 5];   // TFT_eSPI's GLCD face, by columns
        for (int col = 0; col < 5; col++) {
          uint8_t bits = pgm_read_byte(glyph + col);
          for (int row = 0; row < 7; row++)
            if (bits & (1 << row)) g.fillRect(x0 + i * adv + col * sx, y0 + row * sy, sx, sy, color);
        }
      }
    }

    void draw_cells(TFT_eSprite& g) {
      g.fillSprite(colors::kBoardBg);
      for (int r = 0; r < kN; r++)
        for (int c = 0; c < kN; c++) g.fillRoundRect(cell_x(c), cell_x(r), kTile, kTile, 4, colors::kCell);
    }

    // The board as it is; pop: the cells of merged tiles a little bigger,
    // spawned: the new tile's cell (r * kN + c, -1 none) drawn small.
    void draw_board(TFT_eSPI& s, const bool* pop = nullptr, int spawned = -1, int spawn_size = kTile) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      draw_cells(g);
      for (int r = 0; r < kN; r++)
        for (int c = 0; c < kN; c++) {
          int v = board_.cell[r][c];
          if (!v) continue;
          int i = r * kN + c;
          if (i == spawned && spawn_size < kTile) {
            int o = (kTile - spawn_size) / 2;
            g.fillRoundRect(cell_x(c) + o, cell_x(r) + o, spawn_size, spawn_size, 3, colors::tile(v));
            continue;
          }
          draw_tile(g, cell_x(c), cell_x(r), v, pop && pop[i] ? 3 : 0);
        }
      g.pushSprite(kBoardX, kBoardY);
    }

    // The tiles sliding from where they were to where they go (~80ms).
    void animate_slide(TFT_eSPI& s, const Board::Move* m, int n) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      const uint32_t kMs = 80;
      uint32_t t0 = millis();
      for (;;) {
        uint32_t t = millis() - t0;
        if (t >= kMs) break;
        float f = (float)t / kMs;
        f = 1 - (1 - f) * (1 - f);   // ease out
        draw_cells(g);
        for (int i = 0; i < n; i++) {
          float r = m[i].r0 + (m[i].r1 - m[i].r0) * f, c = m[i].c0 + (m[i].c1 - m[i].c0) * f;
          draw_tile(g, cell_x(c), cell_x(r), m[i].power);
        }
        g.pushSprite(kBoardX, kBoardY);
      }
    }

    void do_move(TFT_eSPI& s, int dir) {
      Board before = board_;
      uint32_t score_before = score_;
      Board::Move moves[kN * kN];
      int n = 0;
      if (!board_.slide(dir, score_, moves, &n)) return;   // nothing moves that way
      history_.push_back({before, score_before});
      // merged: a cell two tiles went to
      bool pop[kN * kN] = {};
      int count[kN * kN] = {};
      for (int i = 0; i < n; i++) count[moves[i].r1 * kN + moves[i].c1]++;
      for (int i = 0; i < kN * kN; i++) pop[i] = count[i] > 1;
      bool merged = score_ != score_before;
      if (merged) sound_->sound_clear_lines_123();
      else sound_->sound_cursor();
      // the slide drawn from the board before it
      Board after = board_;
      board_ = before;
      animate_slide(s, moves, n);
      board_ = after;
      int sr = -1, sc = -1;
      board_.spawn(&sr, &sc);
      int spawned = sr * kN + sc;
      draw_board(s, pop, spawned, kTile / 3);
      vTaskDelay(pdMS_TO_TICKS(40));
      draw_board(s, nullptr, spawned, kTile * 2 / 3);
      vTaskDelay(pdMS_TO_TICKS(30));
      draw_board(s);
      draw_scores(s);
      if (!board_.can_move()) {
        new_best_ = Records::get().record(score_);
        result_at_ = millis() + 600;
        result_drawn_ = false;
        state_ = State::RESULT;
      }
    }

    void undo(TFT_eSPI& s) {
      if (history_.empty()) return;
      board_ = history_.back().board;
      score_ = history_.back().score;
      history_.pop_back();
      sound_->sound_hold();
      draw_board(s);
      draw_scores(s);
    }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.START, p.START)) { open_pause(s); return; }
      if (pressed(b.B, p.B)) { undo(s); return; }
      if (pressed(b.UP, p.UP)) do_move(s, 0);
      else if (pressed(b.DOWN, p.DOWN)) do_move(s, 1);
      else if (pressed(b.LEFT, p.LEFT)) do_move(s, 2);
      else if (pressed(b.RIGHT, p.RIGHT)) do_move(s, 3);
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
      modal_->pushSprite(kBoardX + (kBoardW - modal_->width()) / 2, kBoardY + (kBoardW - modal_->height()) / 2);
    }

    void open_pause(TFT_eSPI& s) {
      sound_->sound_pause();
      pause_sel_ = 0;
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
        draw_board(s);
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
      g.setTextColor(colors::kFail, colors::kBg);
      g.drawString("GAME OVER", kResultW / 2, 10, 1);
      g.setTextSize(1);
      char v[3][16];
      snprintf(v[0], 16, "%u", (unsigned)score_);
      snprintf(v[1], 16, "%u", 1u << board_.max_power());
      snprintf(v[2], 16, "%u", (unsigned)Records::get().best());
      static const char* const kLabels[3] = {"SCORE", "BIGGEST TILE", "BEST"};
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
        sound_->sound_fail();
        draw_result(s);
        return;
      }
      if (pressed(b.A, p.A)) { sound_->sound_cursor(); start_game(ctx); }
      else if (pressed(b.B, p.B)) { sound_->sound_cancel(); enter_menu(ctx); }
    }
};

}  // namespace merge
}  // namespace yomogame
