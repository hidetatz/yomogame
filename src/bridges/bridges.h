#pragma once

// BRIDGES: islands with numbers on a square board; join them with bridges,
// straight across or down, one or two between a pair, none crossing, each
// island's number its bridges, all the islands joined into one. Each puzzle
// has one solution (tools/bridges_gen.cpp made and checked them:
// bridges_puzzles.h).
//
// The D-pad moves the cursor island to island. With A held, a direction
// lays a bridge to the next island that way: one, then two, then none
// again. B takes back the last change, START pauses.
//
// EASY 7x7, NORMAL 10x10, HARD 13x13: the setup screen shows the chosen
// size's puzzles as a grid of numbers to start one from (LINK's), those
// cleared lit; cleared marks and each puzzle's best time kept in NVS
// ("bridges"). Drawn from the shell's task, in the look of the other
// built-in games.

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

#include "bridges_puzzles.h"

namespace yomogame {
namespace bridges {

namespace colors {
constexpr uint16_t kBg      = ui::rgb(0x0b1620);   // the theme's screen
constexpr uint16_t kSea     = ui::rgb(0x0a1e2e);
constexpr uint16_t kDot     = ui::rgb(0x183447);   // the cells' centers
constexpr uint16_t kGrid    = ui::rgb(0x1d3a4f);
constexpr uint16_t kAccent  = ui::rgb(0x5ec8f0);
constexpr uint16_t kLabel   = ui::rgb(0x86a9bd);   // the theme's dim
constexpr uint16_t kTitle   = ui::rgb(0xe0f5ff);
constexpr uint16_t kFail    = ui::rgb(0xff8aa0);
constexpr uint16_t kBridge  = ui::rgb(0xe6d3a8);   // planks
constexpr uint16_t kIsland  = ui::rgb(0x2c4a3a);   // a number not met yet
constexpr uint16_t kIslandRim = ui::rgb(0x6fbf8a);
constexpr uint16_t kMet     = ui::rgb(0x6fbf8a);   // met
constexpr uint16_t kOver    = ui::rgb(0xe5484d);   // too many
}  // namespace colors

enum class Difficulty : uint8_t { Easy, Normal, Hard };

struct Spec {
  const char* name;
  int n, cell;
  const uint8_t* data;
  const uint32_t* at;
  int count;
};

inline const Spec& spec(Difficulty d) {
  static const Spec s[3] = {
    {"EASY",   7, 28, kBridgesEasy,   kBridgesEasyAt,   (int)(sizeof(kBridgesEasyAt) / sizeof(kBridgesEasyAt[0]))},
    {"NORMAL", 10, 20, kBridgesNormal, kBridgesNormalAt, (int)(sizeof(kBridgesNormalAt) / sizeof(kBridgesNormalAt[0]))},
    {"HARD",   13, 15, kBridgesHard,   kBridgesHardAt,   (int)(sizeof(kBridgesHardAt) / sizeof(kBridgesHardAt[0]))},
  };
  return s[(int)d];
}

constexpr int kMaxN = 13, kMaxCells = kMaxN * kMaxN;

// Which puzzles of each size are cleared (a bit each) and each one's best
// time (whole seconds, 0: none), kept in NVS ("bridges").
class Records {
  public:
    static constexpr int kMaxPuzzles = 1024;   // (a save from fewer reads back as is)

    static Records& get() { static Records r; return r; }

    bool cleared(Difficulty d, int i) { load(); return bits_[(int)d][i / 8] & (1 << (i % 8)); }

    int cleared_count(Difficulty d, int count) {
      int n = 0;
      for (int i = 0; i < count; i++) n += cleared(d, i);
      return n;
    }

    uint32_t best_ms(Difficulty d, int i) { load(); return best_[(int)d][i] * 1000u; }

    // The puzzle cleared in ms; true: a new best.
    bool record(Difficulty d, int i, uint32_t ms) {
      load();
      uint32_t secs = max<uint32_t>(1, min<uint32_t>(65535, ms / 1000));
      bool was = cleared(d, i);
      uint16_t& b = best_[(int)d][i];
      bool better = b == 0 || secs < b;
      Preferences p;
      if (!p.begin("bridges", false)) return better;
      if (!was) {
        bits_[(int)d][i / 8] |= 1 << (i % 8);
        p.putBytes(kClr[(int)d], bits_[(int)d], sizeof(bits_[0]));
      }
      if (better) {
        b = secs;
        p.putBytes(kBest[(int)d], best_[(int)d], sizeof(best_[0]));
      }
      p.end();
      return better && was;   // the first clear is no "new best"
    }

    // "1:23" ("---" for none)
    static void format(uint32_t ms, char* out, size_t n) {
      if (!ms) { snprintf(out, n, "---"); return; }
      unsigned s = ms / 1000;
      snprintf(out, n, "%u:%02u", s / 60, s % 60);
    }

  private:
    static constexpr const char* kClr[3] = {"clr_easy", "clr_normal", "clr_hard"};
    static constexpr const char* kBest[3] = {"best_easy", "best_normal", "best_hard"};
    uint8_t bits_[3][kMaxPuzzles / 8]{};
    uint16_t best_[3][kMaxPuzzles]{};
    bool loaded_{false};

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("bridges", true)) return;
      for (int i = 0; i < 3; i++) {
        p.getBytes(kClr[i], bits_[i], sizeof(bits_[0]));
        p.getBytes(kBest[i], best_[i], sizeof(best_[0]));
      }
      p.end();
    }
};

class BridgesScene : public Scene {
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
      free_sprite(row_);
      free_sprite(list_spr_);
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

    /* ---- setup screen: the size, then its puzzles' grid (LINK's) ---- */

    static constexpr int kRowX = 12, kRowY = 40;
    static constexpr int kChipW = 50, kChipH = 22, kChipGap = 5;
    static constexpr int kRowW = SCREEN_W, kRowH = 38;
    static constexpr int kListCols = 10, kListRows = 6;
    static constexpr int kItemW = 25, kItemH = 22;
    static constexpr int kListW = kListCols * kItemW, kListH = kListRows * kItemH;
    static constexpr int kListX = (SCREEN_W - kListW) / 2, kListY = 84;
    static_assert(kListY + kListH <= 224, "the grid over the key hints");
    static_assert(sizeof(kBridgesEasyAt) / sizeof(kBridgesEasyAt[0]) <= Records::kMaxPuzzles &&
                  sizeof(kBridgesNormalAt) / sizeof(kBridgesNormalAt[0]) <= Records::kMaxPuzzles &&
                  sizeof(kBridgesHardAt) / sizeof(kBridgesHardAt[0]) <= Records::kMaxPuzzles,
                  "more puzzles than cleared bits");

    static inline Difficulty difficulty_ = Difficulty::Easy;
    static inline int list_sel_[3] = {-1, -1, -1};   // the puzzle chosen, per size (kept while powered)
    static inline bool on_grid_ = false;              // the focus: the grid, else the size's row
    ui::Header header_;
    TFT_eSprite* row_{nullptr};
    TFT_eSprite* list_spr_{nullptr};
    int list_top_{0};
    Repeat key_menu_[4];
    bool menu_dirty_{true};

    int& sel() {
      int& v = list_sel_[(int)difficulty_];
      if (v < 0) {   // at first: the first not cleared yet
        const Spec& sp = spec(difficulty_);
        v = 0;
        while (v < sp.count - 1 && Records::get().cleared(difficulty_, v)) v++;
        list_top_ = max(0, v / kListCols - kListRows / 2);
      }
      return v;
    }

    void enter_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Bridges);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Bridges, nullptr);
      if (!row_) row_ = make_sprite(s, kRowW, kRowH);
      if (!list_spr_) list_spr_ = make_sprite(s, kListW, kListH);
      list_top_ = max(0, sel() / kListCols - kListRows / 2);
      menu_dirty_ = true;
      for (auto& k : key_menu_) k = Repeat();
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    void draw_row(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Bridges);
      if (!row_) return;
      TFT_eSprite& g = *row_;
      bool focused = !on_grid_;
      g.fillSprite(t.screen);
      if (focused) ui::text(g, ">", 3, 5, t.accent, t.screen, 1, ML_DATUM);
      ui::text(g, "DIFFICULTY", kRowX, 5, focused ? t.accent : t.dim, t.screen, 1, ML_DATUM);
      for (int i = 0; i < 3; i++) {
        int x = kRowX + i * (kChipW + kChipGap), y = 12;
        bool sel = i == (int)difficulty_;
        uint16_t bg = t.screen, fg = t.fg, edge = ui::blend(t.accent, t.screen, 90);
        if (sel && focused) { bg = t.accent; fg = t.screen; edge = t.accent; }
        else if (sel)       { bg = ui::blend(t.accent, t.screen, 70); fg = t.title; edge = bg; }
        g.fillRect(x, y, kChipW, kChipH, bg);
        g.drawRect(x, y, kChipW, kChipH, edge);
        ui::text(g, spec((Difficulty)i).name, x + kChipW / 2, y + kChipH / 2, fg, bg, 1, MC_DATUM);
      }
      const Spec& sp = spec(difficulty_);
      char v[24];
      int tx = kRowX + 3 * kChipW + 2 * kChipGap + 12;
      snprintf(v, sizeof(v), "%d x %d", sp.n, sp.n);
      ui::text(g, v, tx, 17, t.fg, t.screen, 1, ML_DATUM);
      snprintf(v, sizeof(v), "%d/%d", Records::get().cleared_count(difficulty_, sp.count), sp.count);
      ui::text(g, v, tx, 29, t.dim, t.screen, 1, ML_DATUM);
      g.pushSprite(0, kRowY - 2);
    }

    void draw_list(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Bridges);
      const Spec& sp = spec(difficulty_);
      int cur = sel();
      int rows = (sp.count + kListCols - 1) / kListCols;
      int row = cur / kListCols;
      if (row < list_top_) list_top_ = row;
      if (row >= list_top_ + kListRows) list_top_ = row - kListRows + 1;
      list_top_ = constrain(list_top_, 0, max(0, rows - kListRows));
      if (list_spr_) {
        TFT_eSprite& g = *list_spr_;
        g.fillSprite(t.screen);
        uint16_t lit = ui::blend(t.accent, t.screen, 70);
        for (int r = 0; r < kListRows; r++)
          for (int c = 0; c < kListCols; c++) {
            int i = (list_top_ + r) * kListCols + c;
            if (i >= sp.count) break;
            int x = c * kItemW, y = r * kItemH;
            bool done = Records::get().cleared(difficulty_, i);
            uint16_t bg = done ? lit : colors::kSea;
            g.fillRect(x + 1, y + 1, kItemW - 2, kItemH - 2, bg);
            char num[5];
            snprintf(num, sizeof(num), "%d", i + 1);
            ui::text(g, num, x + kItemW / 2, y + kItemH / 2, done ? t.title : t.dim, bg, 1, MC_DATUM);
            if (i == cur) {
              uint16_t e = on_grid_ ? t.accent : ui::blend(t.accent, t.screen, 110);
              g.drawRect(x, y, kItemW, kItemH, e);
              if (on_grid_) g.drawRect(x + 1, y + 1, kItemW - 2, kItemH - 2, e);
            }
          }
        g.pushSprite(kListX, kListY);
      }
      int bx = kListX + kListW + 4;
      s.fillRect(bx, kListY, 3, kListH, colors::kGrid);
      if (rows > kListRows) {
        int h = kListH * kListRows / rows, y = kListY + (kListH - h) * list_top_ / (rows - kListRows);
        s.fillRect(bx, y, 3, h, t.dim);
      }
    }

    // Non-null to leave (to the game-select screen).
    Scene* tick_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      if (menu_dirty_) {
        const ui::Theme& t = ui::theme(ui::Sys::Bridges);
        draw_row(s);
        draw_list(s);
        ui::key_hints(s, 231, t.dim, t.screen, t.key_a, on_grid_ ? "PLAY" : "SELECT", t.key_b, "BACK");
        menu_dirty_ = false;
      }
      header_.tick(millis(), ctx.power.status());
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.B, p.B)) {
        if (!on_grid_) return make_select_scene();
        sound_->sound_cancel();
        on_grid_ = false;
        menu_dirty_ = true;
        return nullptr;
      }
      if (pressed(b.A, p.A)) {
        sound_->sound_cursor();
        if (on_grid_) { start_game(ctx, sel()); return nullptr; }
        on_grid_ = true;
        menu_dirty_ = true;
        return nullptr;
      }
      uint32_t now = millis();
      bool up = key_menu_[0].step(b.UP, now), down = key_menu_[1].step(b.DOWN, now);
      bool left = key_menu_[2].step(b.LEFT, now), right = key_menu_[3].step(b.RIGHT, now);
      const Spec& sp = spec(difficulty_);
      bool moved = false;
      if (!on_grid_) {
        int d = right - left, to = (int)difficulty_ + d;
        if (d && to >= 0 && to < 3) { difficulty_ = (Difficulty)to; moved = true; }
      } else {
        int cur = sel(), to = cur;
        if (up && cur >= kListCols) to = cur - kListCols;
        if (down && cur + kListCols < sp.count) to = cur + kListCols;
        if (left && cur > 0) to = cur - 1;
        if (right && cur + 1 < sp.count) to = cur + 1;
        if (to != cur) { sel() = to; moved = true; }
      }
      if (moved) {
        sound_->sound_cursor();
        menu_dirty_ = true;
      }
      return nullptr;
    }

    /* ---- the game ---- */

    static constexpr int kTopY = 7;
    static constexpr int kBoardY = 22;
    static constexpr int kHintY = 230;   // right of the volume bar (x 5-55)
    static constexpr int kNumW = 48, kNumH = 10;
    // directions: up, down, left, right (d ^ 1 the other way)
    static constexpr int8_t kDr[4] = {-1, 1, 0, 0}, kDc[4] = {0, 0, -1, 1};

    int index_{-1};
    int n_{0}, cs_{0}, board_w_{0}, board_x_{0};
    int m_{0};                                  // islands
    uint8_t cell_[kBridgesMaxIslands], num_[kBridgesMaxIslands];
    int8_t isl_at_[kMaxCells];                  // the island on a cell, or -1
    int8_t nb_[kBridgesMaxIslands][4];          // the next island each way, or -1
    uint8_t cnt_[kBridgesMaxIslands][4];        // the bridges each way (both ends kept)
    uint8_t over_[kMaxCells];                   // a bridge over the cell: 0, 1 across, 2 down
    struct Change { uint8_t island, dir, before; };
    std::vector<Change> history_;
    int cur_{0};                                // the cursor's island
    bool laying_{false};                        // A held
    Repeat key_[4];
    uint32_t started_{0}, paused_at_{0}, shown_secs_{0xffffffff};
    bool join_hint_{false};                     // every number met, not all joined
    TFT_eSprite* board_spr_{nullptr};
    TFT_eSprite* num_spr_{nullptr};
    TFT_eSprite* modal_{nullptr};
    uint32_t time_ms_{0};
    bool new_best_{false};
    uint32_t result_at_{0};
    bool result_drawn_{false};
    int pause_sel_{0};

    void start_game(Context& ctx, int index) {
      TFT_eSPI& s = ctx.screen;
      const Spec& sp = spec(difficulty_);
      index_ = index;
      sel() = index;
      const uint8_t* pz = sp.data + sp.at[index];
      n_ = sp.n; cs_ = sp.cell; board_w_ = n_ * cs_;
      board_x_ = (SCREEN_W - board_w_) / 2;
      m_ = pz[0];
      memset(isl_at_, -1, sizeof(isl_at_));
      for (int i = 0; i < m_; i++) {
        cell_[i] = pz[1 + 2 * i];
        num_[i] = pz[2 + 2 * i];
        isl_at_[cell_[i]] = i;
      }
      for (int i = 0; i < m_; i++)
        for (int d = 0; d < 4; d++) {
          nb_[i][d] = -1;
          int r = cell_[i] / n_, c = cell_[i] % n_;
          for (int k = 1;; k++) {
            int rr = r + kDr[d] * k, cc = c + kDc[d] * k;
            if (rr < 0 || rr >= n_ || cc < 0 || cc >= n_) break;
            if (isl_at_[rr * n_ + cc] >= 0) { nb_[i][d] = isl_at_[rr * n_ + cc]; break; }
          }
        }
      memset(cnt_, 0, sizeof(cnt_));
      update_over();
      history_.clear();
      // the cursor: the island nearest the middle
      cur_ = 0;
      int bestd = 1 << 30;
      for (int i = 0; i < m_; i++) {
        int dr = cell_[i] / n_ * 2 - (n_ - 1), dc = cell_[i] % n_ * 2 - (n_ - 1);
        if (dr * dr + dc * dc < bestd) { bestd = dr * dr + dc * dc; cur_ = i; }
      }
      laying_ = false;
      join_hint_ = false;

      free_sprite(board_spr_);
      board_spr_ = make_sprite(s, board_w_, board_w_);
      if (!num_spr_) num_spr_ = make_sprite(s, kNumW, kNumH);

      screen_area::use(s);
      s.fillScreen(colors::kBg);
      draw_frame(s);
      ui::text(s, "TIME", board_x_, kTopY, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, sp.name, board_x_ + board_w_ / 2, kTopY, colors::kAccent, colors::kBg, 1, TC_DATUM);
      ui::text(s, "NO.", board_x_ + board_w_ - 24 - 4, kTopY, colors::kLabel, colors::kBg, 1, TR_DATUM);
      draw_number(s, index_ + 1, board_x_ + board_w_, kTopY - 1, 24, true);
      draw_hints(s);
      draw_board(s);
      started_ = millis();
      shown_secs_ = 0xffffffff;
      draw_time(s);
      for (auto& k : key_) k = Repeat();
      prev_ = ctx.buttons.get();
      state_ = State::PLAYING;
    }

    void draw_frame(TFT_eSPI& s) {
      s.drawRect(board_x_ - 2, kBoardY - 2, board_w_ + 4, board_w_ + 4, colors::kAccent);
    }

    // "A+DIR BRIDGE  B UNDO  START PAUSE"; or, every number met but not all
    // joined, the rule
    void draw_hints(TFT_eSPI& s) {
      s.fillRect(0, kHintY - 1, SCREEN_W - 13, 10, colors::kBg);
      if (join_hint_) {
        ui::text(s, "JOIN ALL THE ISLANDS", board_x_ + board_w_ / 2, kHintY, colors::kFail, colors::kBg, 1, TC_DATUM);
        return;
      }
      struct { const char* text; bool key; } parts[] = {
        {"A+DIR", true}, {" BRIDGE  ", false}, {"B", true}, {" UNDO  ", false},
        {"START", true}, {" PAUSE", false}};
      int w = 0;
      for (auto& p : parts) w += s.textWidth(p.text, 1);
      int x = board_x_ + (board_w_ - w) / 2;
      for (auto& p : parts) {
        ui::text(s, p.text, x, kHintY, p.key ? colors::kAccent : colors::kLabel, colors::kBg, 1, TL_DATUM);
        x += s.textWidth(p.text, 1);
      }
    }

    void draw_number(TFT_eSPI& s, uint32_t v, int x, int y, int w, bool right) {
      char buf[12];
      snprintf(buf, sizeof(buf), "%u", (unsigned)v);
      draw_digits(s, buf, x, y, w, right);
    }

    void draw_digits(TFT_eSPI& s, const char* buf, int x, int y, int w, bool right) {
      if (!num_spr_) return;
      num_spr_->fillSprite(colors::kBg);
      int tw = pixel_text::width(kStatFont, buf);
      pixel_text::draw(*num_spr_, kStatFont, buf, right ? w - tw : 0, 0, TFT_WHITE, colors::kBg);
      num_spr_->pushSprite(right ? x - w : x, y, 0, 0, w, kNumH);
    }

    uint32_t elapsed() const { return millis() - started_; }

    void draw_time(TFT_eSPI& s) {
      uint32_t secs = elapsed() / 1000;
      if (secs == shown_secs_) return;
      shown_secs_ = secs;
      char buf[12];
      snprintf(buf, sizeof(buf), "%u:%02u", (unsigned)(secs / 60), (unsigned)(secs % 60));
      draw_digits(s, buf, board_x_ + 30, kTopY - 1, kNumW, false);
    }

    // The cells between island i and its neighbor in direction d, k = 1..
    template <typename F>
    void each_between(int i, int d, F f) const {
      int j = nb_[i][d];
      if (j < 0) return;
      int r = cell_[i] / n_, c = cell_[i] % n_;
      for (int k = 1;; k++) {
        int x = (r + kDr[d] * k) * n_ + c + kDc[d] * k;
        if (x == cell_[j]) break;
        f(x);
      }
    }

    void update_over() {
      memset(over_, 0, sizeof(over_));
      for (int i = 0; i < m_; i++)
        for (int d = 1; d < 4; d += 2)   // down and right: each bridge once
          if (cnt_[i][d]) each_between(i, d, [&](int x) { over_[x] = d == 1 ? 2 : 1; });
    }

    int bridges_of(int i) const { return cnt_[i][0] + cnt_[i][1] + cnt_[i][2] + cnt_[i][3]; }

    bool all_joined() const {
      bool seen[kBridgesMaxIslands] = {};
      int stack[kBridgesMaxIslands], sp = 0, count = 1;
      seen[0] = true;
      stack[sp++] = 0;
      while (sp) {
        int i = stack[--sp];
        for (int d = 0; d < 4; d++) {
          int j = nb_[i][d];
          if (j >= 0 && cnt_[i][d] && !seen[j]) { seen[j] = true; count++; stack[sp++] = j; }
        }
      }
      return count == m_;
    }

    void set_count(int i, int d, int v) {
      cnt_[i][d] = v;
      cnt_[nb_[i][d]][d ^ 1] = v;
      update_over();
    }

    // A held, direction d: the bridge that way one more (two: none again).
    // false: no island that way, or a bridge would cross one.
    bool lay(int d) {
      int j = nb_[cur_][d];
      if (j < 0) return false;
      int now = cnt_[cur_][d], to = (now + 1) % 3;
      if (now == 0) {
        bool crossed = false;
        int across = d >= 2 ? 1 : 2;
        each_between(cur_, d, [&](int x) { if (over_[x] && over_[x] != across) crossed = true; });
        if (crossed) return false;
      }
      history_.push_back({(uint8_t)cur_, (uint8_t)d, (uint8_t)now});
      set_count(cur_, d, to);
      return true;
    }

    // The cursor's move in direction d: the next island that way, else the
    // nearest one more or less that way.
    int step_to(int d) const {
      if (nb_[cur_][d] >= 0) return nb_[cur_][d];
      int r = cell_[cur_] / n_, c = cell_[cur_] % n_, best = -1, score = 1 << 30;
      for (int i = 0; i < m_; i++) {
        int dr = cell_[i] / n_ - r, dc = cell_[i] % n_ - c;
        int along = dr * kDr[d] + dc * kDc[d], side = abs(kDr[d] ? dc : dr);
        if (along <= 0 || side > along * 2) continue;
        int sc = along + side * 2;
        if (sc < score) { score = sc; best = i; }
      }
      return best;
    }

    void draw_board(TFT_eSPI& s) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      int cs = cs_, h = cs / 2;
      g.fillSprite(colors::kSea);
      for (int c = 0; c < n_ * n_; c++)
        if (isl_at_[c] < 0) g.fillRect((c % n_) * cs + h - 1, (c / n_) * cs + h - 1, 2, 2, colors::kDot);
      // the bridges: one plank line, or two side by side
      int gap = max(2, cs / 7), t = cs >= 20 ? 3 : 2;
      for (int i = 0; i < m_; i++)
        for (int d = 1; d < 4; d += 2) {
          int k = cnt_[i][d];
          if (!k) continue;
          int j = nb_[i][d];
          int x0 = (cell_[i] % n_) * cs + h, y0 = (cell_[i] / n_) * cs + h;
          int x1 = (cell_[j] % n_) * cs + h, y1 = (cell_[j] / n_) * cs + h;
          for (int b = 0; b < k; b++) {
            int off = k == 1 ? 0 : (b ? gap : -gap);
            if (d == 3) g.fillRect(x0, y0 + off - t / 2, x1 - x0, t, colors::kBridge);
            else        g.fillRect(x0 + off - t / 2, y0, t, y1 - y0, colors::kBridge);
          }
        }
      // the islands: green ground, lit once met, red past it
      int rad = cs * 2 / 5;
      for (int i = 0; i < m_; i++) {
        int x = (cell_[i] % n_) * cs + h, y = (cell_[i] / n_) * cs + h;
        int b = bridges_of(i);
        uint16_t fill = b == num_[i] ? colors::kMet : b > num_[i] ? colors::kOver : colors::kIsland;
        uint16_t fg = b == num_[i] ? colors::kBg : TFT_WHITE;
        if (i == cur_) {   // the cursor: a ring, in the accent while laying
          uint16_t rc = laying_ ? colors::kAccent : TFT_WHITE;
          g.fillCircle(x, y, rad + 3, rc);
          g.fillCircle(x, y, rad + 1, colors::kSea);
        }
        g.fillCircle(x, y, rad, colors::kIslandRim);
        g.fillCircle(x, y, rad - 1, fill);
        char num[3];
        snprintf(num, sizeof(num), "%d", num_[i]);
        g.setTextSize(cs >= 28 ? 2 : 1);
        g.setTextDatum(MC_DATUM);
        g.setTextColor(fg);
        g.drawString(num, x + 1, y + 1, 1);
        g.setTextSize(1);
      }
      g.pushSprite(board_x_, kBoardY);
    }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      draw_time(s);
      if (pressed(b.START, p.START)) {
        laying_ = false;
        open_pause(s);
        return;
      }
      bool changed = false, laid = false;
      if (b.A != laying_) { laying_ = b.A; changed = true; }
      uint32_t now = millis();
      bool dir[4] = {key_[0].step(b.UP, now), key_[1].step(b.DOWN, now),
                     key_[2].step(b.LEFT, now), key_[3].step(b.RIGHT, now)};
      bool fresh[4] = {pressed(b.UP, p.UP), pressed(b.DOWN, p.DOWN), pressed(b.LEFT, p.LEFT), pressed(b.RIGHT, p.RIGHT)};
      for (int d = 0; d < 4; d++) {
        if (laying_) {   // one bridge a press (no repeat)
          if (!fresh[d]) continue;
          if (lay(d)) { sound_->sound_cursor(); laid = true; }
          else sound_->sound_fail();
          changed = true;
        } else {
          if (!dir[d]) continue;
          int to = step_to(d);
          if (to >= 0) { cur_ = to; changed = true; }
        }
        break;   // one direction a tick
      }
      if (pressed(b.B, p.B) && !history_.empty()) {
        Change c = history_.back();
        history_.pop_back();
        set_count(c.island, c.dir, c.before);
        cur_ = c.island;
        sound_->sound_hold();
        changed = laid = true;
      }
      if (!changed) return;
      draw_board(s);
      if (laid) check_done(ctx);
    }

    void check_done(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      bool met = true;
      for (int i = 0; i < m_; i++) met &= bridges_of(i) == num_[i];
      bool joined = met && all_joined();
      bool hint = met && !joined;
      if (hint != join_hint_) { join_hint_ = hint; draw_hints(s); }
      if (!joined) return;
      laying_ = false;
      time_ms_ = elapsed();
      new_best_ = Records::get().record(difficulty_, index_, time_ms_);
      result_at_ = millis() + 400;
      result_drawn_ = false;
      state_ = State::RESULT;
    }

    /* ---- pause and result ---- */

    static constexpr int kPauseW = 120, kPauseH = 100;
    static constexpr int kResultW = 180, kResultH = 120;

    bool modal(TFT_eSPI& s, int w, int h) {
      if (modal_ && (modal_->width() != w || modal_->height() != h)) free_sprite(modal_);
      if (!modal_) modal_ = make_sprite(s, w, h);
      if (!modal_) return false;
      modal_->fillSprite(colors::kBg);
      modal_->drawRect(0, 0, w, h, colors::kAccent);
      return true;
    }

    void push_modal() {
      modal_->pushSprite(board_x_ + (board_w_ - modal_->width()) / 2, kBoardY + (board_w_ - modal_->height()) / 2);
    }

    void open_pause(TFT_eSPI& s) {
      sound_->sound_pause();
      paused_at_ = millis();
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
        started_ += millis() - paused_at_;   // the pause doesn't count
        s.fillRect(board_x_ - 2, kBoardY - 2, board_w_ + 4, board_w_ + 4, colors::kBg);
        draw_frame(s);
        draw_board(s);
        for (auto& k : key_) k = Repeat();
        state_ = State::PLAYING;
      } else if (chosen == 1) {
        sound_->sound_cancel();
        start_game(ctx, index_);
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
      Records::format(Records::get().best_ms(difficulty_, index_), v[1], 16);
      snprintf(v[2], 16, "%d", index_ + 1);
      static const char* const kLabels[3] = {"TIME", "BEST", "PUZZLE"};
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
        {"A", true}, {" NEXT   ", false}, {"B", true}, {" MENU", false}};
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
        s.fillRect(0, kHintY - 1, SCREEN_W - 13, 10, colors::kBg);   // the play's keys: the result has its own
        draw_result(s);
        return;
      }
      const Spec& sp = spec(difficulty_);
      if (pressed(b.A, p.A)) {   // the next in the grid (after the last: the menu)
        sound_->sound_cursor();
        if (index_ + 1 < sp.count) start_game(ctx, index_ + 1);
        else enter_menu(ctx);
      } else if (pressed(b.B, p.B)) { sound_->sound_cancel(); enter_menu(ctx); }
    }
};

}  // namespace bridges
}  // namespace yomogame
