#pragma once

// SameGame: a board of colored blocks; A removes the group under the cursor
// (two or more of a color, joined up, down, left or right), the blocks above
// fall into the gap and empty columns close up from the right. A group of n
// scores (n - 2)^2. A stage ends when no group is left: with no more blocks
// left than its goal, the next stage follows, the score going on (an empty
// board adds 1000); with more, the game is over, the score so far its result
// (the best kept). B takes back the last removal (as many as were made, in
// the stage).
//
// The stages grow harder: from 12x8 in 3 colors to 16x11 in 5, then that
// with the goal tightening. The board is about 240 wide each time, the
// cells smaller as it grows (15px at the smallest: 12px was too fine).
//
// Drawn from the shell's task (tick()), over the whole screen area but the
// battery's column on the right; the look follows Tetris's (the menu's 6x8
// face for labels, Pixel Operator for numbers, its pause and result menus).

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
namespace samegame {

namespace colors {
constexpr uint16_t kBg      = ui::rgb(0x14101d);   // the theme's screen
constexpr uint16_t kBoardBg = ui::rgb(0x0c0912);
constexpr uint16_t kGrid    = ui::rgb(0x18122a);
constexpr uint16_t kAccent  = ui::rgb(0xb48cf0);   // frames, the chosen item
constexpr uint16_t kLabel   = ui::rgb(0x9a8cb8);   // labels: the theme's dim
constexpr uint16_t kTitle   = ui::rgb(0xf0e6ff);
constexpr uint16_t kFail    = ui::rgb(0xff8aa0);
// orange-red, deep yellow, emerald, cyan-blue, brown: kept apart (a purple
// was hard to tell from the blue, a pink from the red)
constexpr uint32_t kBlocks[5] = {0xf0502a, 0xf2b20a, 0x18c48a, 0x2a9ef0, 0x9c6b45};
}  // namespace colors

// A stage's board, and its goal: at most `allow` blocks left.
struct Spec { int cols, rows, colors, cell, allow; };

// The goals were set from a simulated player (avoiding the commonest color,
// the best of 30 tries): its median left was 0 on 3 colors, 2-3 on 4, 12
// (15x10) and 13 (16x11) on 5; a person does worse, so the goals are looser.
inline Spec stage_spec(int stage) {
  static const Spec k[] = {
    {12, 8, 3, 20, 10}, {15, 10, 3, 16, 5},
    {12, 8, 4, 20, 15}, {15, 10, 4, 16, 12}, {16, 11, 4, 15, 10},
    {15, 10, 5, 16, 25}, {16, 11, 5, 15, 25},
  };
  constexpr int n = sizeof(k) / sizeof(k[0]);
  if (stage <= n) return k[stage - 1];
  Spec s = k[n - 1];   // past the table: the last, its goal 3 tighter a stage, to 13
  s.allow = max(13, 25 - 3 * (stage - n));
  return s;
}

constexpr int kMaxCols = 16, kMaxRows = 11;
constexpr int kBoardW = 240;   // the band the board is centered in
constexpr int kClearBonus = 1000;

// The best score, kept in NVS ("samegame", "best": the bests of the old
// difficulties, under other keys, are left).
class Records {
  public:
    static Records& get() { static Records r; return r; }

    uint32_t best() { load(); return best_; }

    // true if score is a new best (and saved).
    bool record(uint32_t score) {
      load();
      if (score == 0 || score <= best_) return false;
      best_ = score;
      Preferences p;
      if (p.begin("samegame", false)) { p.putUInt("best", score); p.end(); }
      return true;
    }

  private:
    uint32_t best_{0};
    bool loaded_{false};

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("samegame", true)) return;   // nothing saved yet
      best_ = p.getUInt("best", 0);
      p.end();
    }
};

// The blocks: 0 empty, 1..colors. Row 0 is the top.
class Board {
  public:
    int cols{0}, rows{0}, ncolors{0};
    using Mask = bool[kMaxRows][kMaxCols];

    void reset(const Spec& s) {
      cols = s.cols; rows = s.rows; ncolors = s.colors;
      do {
        for (int r = 0; r < rows; r++)
          for (int c = 0; c < cols; c++) cell_[r][c] = 1 + esp_random() % ncolors;
      } while (!has_moves());
    }

    uint8_t at(int c, int r) const { return cell_[r][c]; }

    // The group at (c, r) into mask (cleared first); its size (0 on an
    // empty cell, 1 for a block alone).
    int group(int c, int r, Mask& mask) const {
      memset(mask, 0, sizeof(Mask));
      uint8_t k = cell_[r][c];
      if (!k) return 0;
      int16_t stack[kMaxRows * kMaxCols];
      int sp = 0, n = 0;
      stack[sp++] = r * kMaxCols + c;
      mask[r][c] = true;
      while (sp) {
        int v = stack[--sp], rr = v / kMaxCols, cc = v % kMaxCols;
        n++;
        static const int8_t d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (auto& e : d) {
          int nc = cc + e[0], nr = rr + e[1];
          if (nc < 0 || nc >= cols || nr < 0 || nr >= rows) continue;
          if (mask[nr][nc] || cell_[nr][nc] != k) continue;
          mask[nr][nc] = true;
          stack[sp++] = nr * kMaxCols + nc;
        }
      }
      return n;
    }

    // Where a block left on the board goes: down its column from r0 to r1,
    // then left from column c0 to c1.
    struct Move { uint8_t k, c0, r0, r1, c1; };

    // Takes the masked blocks out: those above fall, empty columns close up.
    // Every block left goes into moves (if given; rows * cols of room);
    // returns how many.
    int remove(const Mask& mask, Move* moves = nullptr) {
      for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++)
          if (mask[r][c]) cell_[r][c] = 0;
      int to_col = 0, n = 0;
      for (int c = 0; c < cols; c++) {
        int to = rows - 1;
        for (int r = rows - 1; r >= 0; r--)
          if (cell_[r][c]) {
            uint8_t k = cell_[r][c];
            if (moves) moves[n] = {k, (uint8_t)c, (uint8_t)r, (uint8_t)to, (uint8_t)to_col};
            n++;
            cell_[r][c] = 0;
            cell_[to--][to_col] = k;
          }
        if (to < rows - 1) to_col++;   // the column kept something
      }
      return n;
    }

    bool has_moves() const {
      for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
          uint8_t k = cell_[r][c];
          if (!k) continue;
          if (c + 1 < cols && cell_[r][c + 1] == k) return true;
          if (r + 1 < rows && cell_[r + 1][c] == k) return true;
        }
      return false;
    }

    int left() const {
      int n = 0;
      for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) n += cell_[r][c] != 0;
      return n;
    }

  private:
    uint8_t cell_[kMaxRows][kMaxCols]{};
};

class SameGameScene : public Scene {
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

    bool pressed(bool now, bool before) { return now && !before; }

    /* ---- setup screen: the best score and START (MERGE's) ---- */

    static constexpr int kIcon = 96;
    static constexpr int kIconX = 34, kIconY = 76;
    static constexpr int kMenuX = 160;   // the best and START, left edge
    ui::Header header_;
    TFT_eSprite* icon_{nullptr};
    int icon_key_{-1};

    void enter_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::SameGame);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::SameGame, nullptr);
      ui::text(s, "BEST", kMenuX, 86, t.dim, t.screen, 1, TL_DATUM);
      char v[12];
      uint32_t best = Records::get().best();
      if (best) snprintf(v, sizeof(v), "%u", (unsigned)best);
      else snprintf(v, sizeof(v), "---");
      ui::text(s, v, kMenuX, 100, TFT_WHITE, t.screen, 3, TL_DATUM);
      s.fillRect(kMenuX, 140, 84, 26, t.accent);
      ui::text(s, "START", kMenuX + 42, 153, t.screen, t.accent, 2, MC_DATUM);
      ui::key_hints(s, 231, t.dim, t.screen, t.key_a, "START", t.key_b, "BACK");
      if (!icon_) icon_ = make_sprite(s, kIcon, kIcon);
      icon_key_ = -1;
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    // Non-null to leave (to the game-select screen).
    Scene* tick_menu(Context& ctx) {
      uint32_t ms = millis();
      header_.tick(ms, ctx.power.status());
      if (icon_) {
        ui::Anim a = ui::anim_at(ms);
        if (a.scan != icon_key_) {
          icon_key_ = a.scan;
          const ui::Theme& t = ui::theme(ui::Sys::SameGame);
          icon_->fillSprite(t.screen);
          ui::draw_icon(*icon_, ui::Sys::SameGame, 0, 0, 2, 1, a, t.screen);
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

    static constexpr int kBoardX = (SCREEN_W - kBoardW) / 2;   // centered on the screen
    static constexpr int kBoardY = 32;
    static constexpr int kTopY = 9;          // the score line's labels
    static constexpr int kInfoY = 204;       // the group's size and score
    static constexpr int kHintY = 218;       // above the volume bar (y 230)
    static constexpr int kNumW = 48, kNumH = 10;   // the score's field: clear of "STAGE n" mid-line
    static_assert(kBoardX + kBoardW + 2 < kGameBatteryX, "the board under the battery");

    Board board_;
    Board::Mask group_{};
    int group_n_{0};
    int cx_{0}, cy_{0};
    uint32_t score_{0};
    int stage_{1};
    Spec spec_{stage_spec(1)};   // the stage's
    int board_w_{0}, board_h_{0}, board_x_{0};   // the stage's board (cols x cell may fall short of 240)
    ui::KeyRepeat key_[4];   // up, down, left, right
    TFT_eSprite* board_spr_{nullptr};
    TFT_eSprite* num_spr_{nullptr};
    TFT_eSprite* modal_{nullptr};

    // before each removal, for B (undo)
    struct Snapshot { Board board; uint32_t score; int cx, cy; };
    std::vector<Snapshot> history_;

    // result
    bool cleared_{false}, all_clear_{false}, new_best_{false};
    uint32_t result_at_{0};
    bool result_drawn_{false};

    // pause
    int pause_sel_{0};   // RESUME, RESTART, QUIT

    // A new game (stage 1, the score 0), or the next stage (next_stage).
    void start_game(Context& ctx, bool next_stage = false) {
      TFT_eSPI& s = ctx.screen;
      if (next_stage) stage_++;
      else { stage_ = 1; score_ = 0; }
      spec_ = stage_spec(stage_);
      const Spec& sp = spec_;
      board_.reset(sp);
      history_.clear();
      board_w_ = sp.cols * sp.cell;
      board_h_ = sp.rows * sp.cell;
      board_x_ = kBoardX + (kBoardW - board_w_) / 2;
      cx_ = sp.cols / 2;
      cy_ = sp.rows - 1;
      free_sprite(board_spr_);
      board_spr_ = make_sprite(s, board_w_, board_h_);
      if (!num_spr_) num_spr_ = make_sprite(s, kNumW, kNumH);

      screen_area::use(s);
      s.fillScreen(colors::kBg);
      draw_frame(s);
      ui::text(s, "SCORE", kBoardX, kTopY, colors::kLabel, colors::kBg, 1, TL_DATUM);
      char st[16];
      snprintf(st, sizeof(st), "STAGE %d", stage_);
      ui::text(s, st, kBoardX + kBoardW / 2, kTopY, colors::kAccent, colors::kBg, 1, TC_DATUM);
      ui::text(s, "LEFT", kBoardX + kBoardW - kLeftW - 4, kTopY, colors::kLabel, colors::kBg, 1, TR_DATUM);
      find_group();
      draw_hints(s);
      draw_board(s);
      draw_numbers(s);
      draw_info(s);
      for (auto& k : key_) k = ui::KeyRepeat();
      prev_ = ctx.buttons.get();
      state_ = State::PLAYING;
    }

    // "A REMOVE  B UNDO  START PAUSE", the keys in the accent
    void draw_hints(TFT_eSPI& s) {
      struct { const char* text; bool key; } parts[] = {
        {"A", true}, {" REMOVE  ", false}, {"B", true}, {" UNDO  ", false},
        {"START", true}, {" PAUSE", false}};
      int w = 0;
      for (auto& p : parts) w += s.textWidth(p.text, 1);
      int x = kBoardX + (kBoardW - w) / 2;
      for (auto& p : parts) {
        ui::text(s, p.text, x, kHintY, p.key ? colors::kAccent : colors::kLabel, colors::kBg, 1, TL_DATUM);
        x += s.textWidth(p.text, 1);
      }
    }

    void find_group() {
      group_n_ = board_.group(cx_, cy_, group_);
    }

    // One block: Tetris's bevel (lighter top left, darker bottom right);
    // in the group the cursor is on, edged in white.
    static void block(TFT_eSprite& g, int x, int y, int size, uint16_t base, bool marked) {
      int bevel = size >= 18 ? 3 : 2;
      uint16_t light = ui::blend(TFT_WHITE, base, 90), dark = ui::blend(TFT_BLACK, base, 100);
      g.fillRect(x, y, size, size, dark);
      g.fillRect(x, y, size - bevel, size - bevel, light);
      g.fillRect(x + bevel, y + bevel, size - 2 * bevel, size - 2 * bevel, base);
      if (marked) g.drawRect(x, y, size, size, TFT_WHITE);
    }

    // The board into its sprite and out; flash: the group white (being
    // removed).
    void draw_board(TFT_eSPI& s, bool flash = false) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      const Spec& sp = spec_;
      int cs = sp.cell;
      g.fillSprite(colors::kBoardBg);
      for (int r = 0; r < sp.rows; r++)
        for (int c = 0; c < sp.cols; c++) {
          int x = c * cs, y = r * cs;
          uint8_t k = board_.at(c, r);
          if (!k) {
            g.drawFastVLine(x + cs - 1, y, cs, colors::kGrid);
            g.drawFastHLine(x, y + cs - 1, cs - 1, colors::kGrid);
            continue;
          }
          uint16_t base = ui::rgb(colors::kBlocks[k - 1]);
          if (flash && group_[r][c]) { g.fillRect(x, y, cs - 1, cs - 1, TFT_WHITE); continue; }
          block(g, x, y, cs - 1, base, group_n_ >= 2 && group_[r][c]);
        }
      // the cursor
      g.drawRect(cx_ * cs - 1, cy_ * cs - 1, cs + 1, cs + 1, TFT_WHITE);
      g.pushSprite(board_x_, kBoardY);
    }

    // The blocks left after a removal, moving to their places: falling
    // (speeding up, as dropped), then the columns sliding left (slowing
    // down). Each step is drawn whole and sent; ~10ms a step.
    void animate_moves(const Board::Move* m, int n) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      const Spec& sp = spec_;
      int cs = sp.cell;
      int fall = 0, slide = 0;
      for (int i = 0; i < n; i++) {
        fall = max(fall, m[i].r1 - m[i].r0);
        slide = max(slide, m[i].c0 - m[i].c1);
      }
      auto frame = [&](int phase, int t, int total) {   // t / total of the phase done
        g.fillSprite(colors::kBoardBg);
        for (int r = 0; r < sp.rows; r++)
          for (int c = 0; c < sp.cols; c++) {
            g.drawFastVLine(c * cs + cs - 1, r * cs, cs, colors::kGrid);
            g.drawFastHLine(c * cs, r * cs + cs - 1, cs - 1, colors::kGrid);
          }
        for (int i = 0; i < n; i++) {
          int x = m[i].c0 * cs, y = m[i].r0 * cs;
          if (phase == 0) {
            y += (m[i].r1 - m[i].r0) * cs * t * t / (total * total);   // ease in
          } else {
            y = m[i].r1 * cs;
            int u = total - t;
            x -= (m[i].c0 - m[i].c1) * cs * (total * total - u * u) / (total * total);   // ease out
          }
          block(g, x, y, cs - 1, ui::rgb(colors::kBlocks[m[i].k - 1]), false);
        }
        g.pushSprite(board_x_, kBoardY);
      };
      auto run = [&](int phase, uint32_t ms) {
        uint32_t t0 = millis();
        for (;;) {
          uint32_t t = millis() - t0;
          if (t >= ms) break;
          frame(phase, (int)t, (int)ms);
        }
      };
      if (fall) run(0, min(50 + 18 * fall, 160));
      if (slide) {
        if (fall) frame(0, 1, 1);
        run(1, min(60 + 14 * slide, 140));
      }
    }

    // A number in a field w wide (at most kNumW), from x or (right) to x.
    void draw_number(TFT_eSPI& s, uint32_t v, int x, int y, int w, bool right) {
      if (!num_spr_) return;
      char buf[12];
      snprintf(buf, sizeof(buf), "%u", (unsigned)v);
      num_spr_->fillSprite(colors::kBg);
      int tw = pixel_text::width(kStatFont, buf);
      pixel_text::draw(*num_spr_, kStatFont, buf, right ? w - tw : 0, 0, TFT_WHITE, colors::kBg);
      num_spr_->pushSprite(right ? x - w : x, y, 0, 0, w, kNumH);
    }

    static constexpr int kLeftW = 30;   // the blocks left: up to 260

    void draw_numbers(TFT_eSPI& s) {
      draw_number(s, score_, kBoardX + 34, kTopY - 1, kNumW, false);
      draw_number(s, board_.left(), kBoardX + kBoardW, kTopY - 1, kLeftW, true);
    }

    // Under the board: the group the cursor is on, "5 BLOCKS  +9".
    // Under the board: the stage's goal on the left (lit once met), the
    // group the cursor is on on the right, "5 BLOCKS  +9".
    void draw_info(TFT_eSPI& s) {
      s.fillRect(kBoardX, kInfoY - 1, kBoardW, 10, colors::kBg);
      char buf[32];
      snprintf(buf, sizeof(buf), "GOAL: %d OR LESS", spec_.allow);
      bool met = board_.left() <= spec_.allow;
      ui::text(s, buf, kBoardX, kInfoY, met ? colors::kAccent : colors::kLabel, colors::kBg, 1, TL_DATUM);
      if (group_n_ < 2) return;
      snprintf(buf, sizeof(buf), "%d BLOCKS  +%d", group_n_, (group_n_ - 2) * (group_n_ - 2));
      ui::text(s, buf, kBoardX + kBoardW, kInfoY, colors::kTitle, colors::kBg, 1, TR_DATUM);
    }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.START, p.START)) { open_pause(s); return; }

      uint32_t now = millis();
      const Spec& sp = spec_;
      int dx = 0, dy = 0;
      if (key_[0].step(b.UP, now) != ui::KeyRepeat::None) dy = -1;
      if (key_[1].step(b.DOWN, now) != ui::KeyRepeat::None) dy = +1;
      if (key_[2].step(b.LEFT, now) != ui::KeyRepeat::None) dx = -1;
      if (key_[3].step(b.RIGHT, now) != ui::KeyRepeat::None) dx = +1;
      int nx = constrain(cx_ + dx, 0, sp.cols - 1), ny = constrain(cy_ + dy, 0, sp.rows - 1);
      if (nx != cx_ || ny != cy_) {
        bool was_group = group_n_ >= 2 && group_[ny][nx];
        cx_ = nx; cy_ = ny;
        if (!was_group) find_group();   // moving inside the group keeps it
        draw_board(s);
        draw_info(s);
      }

      if (pressed(b.A, p.A) && group_n_ >= 2) remove_group(ctx);
      else if (pressed(b.B, p.B)) undo(s);
    }

    // The board as it was before the last removal (nothing before the first).
    bool undo(TFT_eSPI& s) {
      if (history_.empty()) return false;
      const Snapshot& h = history_.back();
      board_ = h.board;
      score_ = h.score;
      cx_ = h.cx; cy_ = h.cy;
      history_.pop_back();
      sound_->sound_hold();
      find_group();
      draw_board(s);
      draw_numbers(s);
      draw_info(s);
      return true;
    }

    // The board's frame, 1px out from the blocks all round (each cell's
    // gap is on its right and bottom, so it is 1px nearer there).
    void draw_frame(TFT_eSPI& s) {
      s.drawRect(board_x_ - 2, kBoardY - 2, board_w_ + 3, board_h_ + 3, colors::kAccent);
    }

    // The board's area again, without the modal over it.
    void redraw_board_area(TFT_eSPI& s) {
      s.fillRect(board_x_ - 2, kBoardY - 2, board_w_ + 4, board_h_ + 4, colors::kBg);
      draw_frame(s);
      draw_board(s);
    }

    void remove_group(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      int n = group_n_;
      if (n >= 10) sound_->sound_tetris();
      else sound_->sound_clear_lines_123();
      draw_board(s, true);
      vTaskDelay(pdMS_TO_TICKS(50));
      history_.push_back({board_, score_, cx_, cy_});
      static Board::Move moves[kMaxRows * kMaxCols];
      int nmoves = board_.remove(group_, moves);
      animate_moves(moves, nmoves);
      score_ += (uint32_t)((n - 2) * (n - 2));
      find_group();
      bool over = !board_.has_moves();
      all_clear_ = board_.left() == 0;
      cleared_ = board_.left() <= spec_.allow;   // the stage passed (once over)
      if (over && all_clear_) score_ += kClearBonus;
      draw_board(s);
      draw_numbers(s);
      draw_info(s);
      if (over) {
        new_best_ = !cleared_ && Records::get().record(score_);   // the game's end
        result_at_ = millis() + 600;
        result_drawn_ = false;
        state_ = State::RESULT;
      }
    }

    /* ---- pause and result: Tetris's menus ---- */

    static constexpr int kPauseW = 120, kPauseH = 100;
    static constexpr int kResultW = 200, kResultH = 128;

    // A modal centered on the board (the sprite made at its size).
    bool modal(TFT_eSPI& s, int w, int h) {
      if (modal_ && (modal_->width() != w || modal_->height() != h)) free_sprite(modal_);
      if (!modal_) modal_ = make_sprite(s, w, h);
      if (!modal_) return false;
      modal_->fillSprite(colors::kBg);
      modal_->drawRect(0, 0, w, h, colors::kAccent);
      return true;
    }

    void push_modal() {
      modal_->pushSprite(board_x_ + (board_w_ - modal_->width()) / 2, kBoardY + (board_h_ - modal_->height()) / 2);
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
      // A takes the chosen item; B or START resumes
      int chosen = (pressed(b.B, p.B) || pressed(b.START, p.START)) ? 0 : pressed(b.A, p.A) ? pause_sel_ : -1;
      if (chosen == 0) {
        sound_->sound_resume();
        redraw_board_area(s);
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
      g.setTextColor(cleared_ ? colors::kAccent : colors::kFail, colors::kBg);
      g.drawString(!cleared_ ? "GAME OVER" : all_clear_ ? "ALL CLEAR!" : "STAGE CLEAR!", kResultW / 2, 10, 1);
      g.setTextSize(1);

      // a stage cleared: the score, the blocks left, the next stage's
      // board; the end: the score, the stages cleared, the best
      char v[3][24];
      snprintf(v[0], 24, "%u", (unsigned)score_);
      if (cleared_) {
        Spec nx = stage_spec(stage_ + 1);
        snprintf(v[1], 24, "%d", board_.left());
        snprintf(v[2], 24, "%dx%d, %d COLORS", nx.cols, nx.rows, nx.colors);
      } else {
        snprintf(v[1], 24, "%d", stage_ - 1);
        snprintf(v[2], 24, "%u", (unsigned)Records::get().best());
      }
      const char* const kLabels[3] = {"SCORE", cleared_ ? "BLOCKS LEFT" : "STAGES CLEARED", cleared_ ? "NEXT" : "BEST"};
      for (int i = 0; i < 3; i++) {
        int y = 38 + i * 16;
        g.setTextDatum(TL_DATUM);
        g.setTextColor(colors::kLabel, colors::kBg);
        g.drawString(kLabels[i], 16, y, 1);
        g.setTextDatum(TR_DATUM);
        g.setTextColor(TFT_WHITE, colors::kBg);
        g.drawString(v[i], kResultW - 16, y, 1);
      }
      if (all_clear_) {
        g.setTextDatum(TL_DATUM);
        g.setTextColor(colors::kLabel, colors::kBg);
        g.drawString("CLEAR BONUS +1000", 16, 38 + 3 * 16 + 6, 1);
      }
      if (new_best_) {
        g.setTextDatum(TR_DATUM);
        g.setTextColor(colors::kTitle, colors::kBg);
        g.drawString("NEW BEST!", kResultW - 16, 38 + 3 * 16 + 6, 1);   // under the best
      }

      // "A NEXT STAGE", or "A RETRY   B MENU"
      struct Part { const char* text; bool key; };
      static const Part kNext[] = {{"A", true}, {" NEXT STAGE", false}};
      static const Part kEnd[] = {{"A", true}, {" RETRY   ", false}, {"B", true}, {" MENU", false}};
      const Part* parts = cleared_ ? kNext : kEnd;
      int nparts = cleared_ ? 2 : 4;
      int w = 0;
      for (int i = 0; i < nparts; i++) w += g.textWidth(parts[i].text, 1);
      int x = (kResultW - w) / 2;
      g.setTextDatum(TL_DATUM);
      for (int i = 0; i < nparts; i++) {
        const Part& p = parts[i];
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
        if (cleared_) sound_->sound_success();
        else sound_->sound_fail();
        s.fillRect(0, kHintY - 1, SCREEN_W - 13, 10, colors::kBg);   // the play's keys: the result has its own
        draw_result(s);
        return;
      }
      if (cleared_) {   // only on: the next stage
        if (pressed(b.A, p.A)) { sound_->sound_cursor(); start_game(ctx, true); }
        return;
      }
      if (pressed(b.A, p.A)) { sound_->sound_cursor(); start_game(ctx); }
      else if (pressed(b.B, p.B)) { sound_->sound_cancel(); enter_menu(ctx); }
    }
};

}  // namespace samegame
}  // namespace yomogame
