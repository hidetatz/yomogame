#pragma once

// LINK: pairs of numbers on a square board; join each pair with a line,
// the lines together covering every cell. Each puzzle has one solution
// (tools/link_gen.cpp made and checked them: link_puzzles.h).
//
// The cursor moves with the D-pad. A held on a number starts its line
// there (clearing the one it had), on a line goes on from that cell; moving
// with A held draws, back over the line takes it back, and crossing another
// line cuts it. B takes back the last stroke, START pauses.
//
// EASY 6x6, NORMAL 8x8, HARD 10x10: the setup screen shows the chosen
// size's puzzles as a grid of numbers to start one from, those cleared lit
// (kept in NVS, "link"). Drawn from the shell's task, in
// the look of Tetris and SameGame.

#include <Arduino.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <array>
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

#include "link_puzzles.h"

namespace yomogame {
namespace link {

namespace colors {
constexpr uint16_t kBg      = ui::rgb(0x141009);   // the theme's screen
constexpr uint16_t kBoardBg = ui::rgb(0x0c0a06);
constexpr uint16_t kGrid    = ui::rgb(0x2a2216);
constexpr uint16_t kAccent  = ui::rgb(0xf5a524);
constexpr uint16_t kLabel   = ui::rgb(0xb09a74);   // the theme's dim
constexpr uint16_t kTitle   = ui::rgb(0xfff1d6);
constexpr uint16_t kFail    = ui::rgb(0xff8aa0);
// a color a pair, by number
constexpr uint32_t kLines[kLinkMaxPairs] = {
  0xe5484d, 0x3a7bf0, 0x3fbf6a, 0xf2c21b, 0xf08c28, 0x2fd0d8, 0xe05ad8,
  0xa86a3c, 0x9b6cf0, 0xe8e8ee, 0x8a8f9e, 0xa6d93a, 0xf4a3b4, 0x1f9e8e,
};
}  // namespace colors

enum class Difficulty : uint8_t { Easy, Normal, Hard };

struct Spec {
  const char* name;
  const char* about;
  int n, cell;
  const LinkPuzzle* puzzles;
  int count;
};

inline const Spec& spec(Difficulty d) {
  static const Spec s[3] = {
    {"EASY",   "6 x 6, 5 TO 7 PAIRS",   6, 32, kLinkEasy,   (int)(sizeof(kLinkEasy) / sizeof(kLinkEasy[0]))},
    {"NORMAL", "8 x 8, 8 TO 10 PAIRS",  8, 24, kLinkNormal, (int)(sizeof(kLinkNormal) / sizeof(kLinkNormal[0]))},
    {"HARD",   "10 x 10, 12 TO 14 PAIRS", 10, 20, kLinkHard, (int)(sizeof(kLinkHard) / sizeof(kLinkHard[0]))},
  };
  return s[(int)d];
}

constexpr int kMaxN = 10, kMaxCells = kMaxN * kMaxN;

// Which puzzles of each size are cleared (a bit each), kept in NVS ("link").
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

    void set_cleared(Difficulty d, int i) {
      if (cleared(d, i)) return;
      bits_[(int)d][i / 8] |= 1 << (i % 8);
      Preferences p;
      if (p.begin("link", false)) { p.putBytes(kKeys[(int)d], bits_[(int)d], sizeof(bits_[0])); p.end(); }
    }

    // "1:23"
    static void format(uint32_t ms, char* out, size_t n) {
      unsigned s = ms / 1000;
      snprintf(out, n, "%u:%02u", s / 60, s % 60);
    }

  private:
    static constexpr const char* kKeys[3] = {"clr_easy", "clr_normal", "clr_hard"};
    uint8_t bits_[3][kMaxPuzzles / 8]{};
    bool loaded_{false};

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("link", true)) return;
      for (int i = 0; i < 3; i++) p.getBytes(kKeys[i], bits_[i], sizeof(bits_[0]));
      p.end();
    }
};

// The lines drawn: each pair's, as cells from one of its numbers.
struct Lines {
  std::array<std::vector<uint8_t>, kLinkMaxPairs> path;
  bool operator==(const Lines& o) const { return path == o.path; }
};

class LinkScene : public Scene {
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

    // A held direction repeats sooner than the menus' (drawing a line).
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

    /* ---- setup screen: the size, then its puzzles' grid ---- */

    // the size's row (Tetris's chips)
    static constexpr int kRowX = 12, kRowY = 40;
    static constexpr int kChipW = 50, kChipH = 22, kChipGap = 5;
    static constexpr int kRowW = SCREEN_W, kRowH = 38;
    // the grid: 10 numbers a row, 6 rows shown, scrolling
    static constexpr int kListCols = 10, kListRows = 6;
    static constexpr int kItemW = 25, kItemH = 22;
    static constexpr int kListW = kListCols * kItemW, kListH = kListRows * kItemH;
    static constexpr int kListX = (SCREEN_W - kListW) / 2, kListY = 84;
    static_assert(kListY + kListH <= 224, "the grid over the key hints");
    static_assert(sizeof(kLinkEasy) / sizeof(kLinkEasy[0]) <= Records::kMaxPuzzles &&
                  sizeof(kLinkNormal) / sizeof(kLinkNormal[0]) <= Records::kMaxPuzzles &&
                  sizeof(kLinkHard) / sizeof(kLinkHard[0]) <= Records::kMaxPuzzles, "more puzzles than cleared bits");

    static inline Difficulty difficulty_ = Difficulty::Easy;
    static inline int list_sel_[3] = {-1, -1, -1};   // the puzzle chosen, per size (kept while powered)
    static inline bool on_grid_ = false;              // the focus: the grid, else the size's row
    ui::Header header_;
    TFT_eSprite* row_{nullptr};
    TFT_eSprite* list_spr_{nullptr};
    int list_top_{0};                                 // the grid's first row shown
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
      const ui::Theme& t = ui::theme(ui::Sys::Link);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Link, nullptr);
      if (!row_) row_ = make_sprite(s, kRowW, kRowH);
      if (!list_spr_) list_spr_ = make_sprite(s, kListW, kListH);
      list_top_ = max(0, sel() / kListCols - kListRows / 2);
      menu_dirty_ = true;
      for (auto& k : key_menu_) k = Repeat();
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    void draw_row(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Link);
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
      // the size and how many are cleared, right of the chips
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
      const ui::Theme& t = ui::theme(ui::Sys::Link);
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
            uint16_t bg = done ? lit : colors::kBoardBg;
            g.fillRect(x + 1, y + 1, kItemW - 2, kItemH - 2, bg);
            char num[5];
            snprintf(num, sizeof(num), "%d", i + 1);
            ui::text(g, num, x + kItemW / 2, y + kItemH / 2, done ? t.title : t.dim, bg, 1, MC_DATUM);
            if (i == cur) {   // the chosen one: lit up while the grid has the focus
              uint16_t e = on_grid_ ? t.accent : ui::blend(t.accent, t.screen, 110);
              g.drawRect(x, y, kItemW, kItemH, e);
              if (on_grid_) g.drawRect(x + 1, y + 1, kItemW - 2, kItemH - 2, e);
            }
          }
        g.pushSprite(kListX, kListY);
      }
      // where the view is: a bar right of the grid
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
        const ui::Theme& t = ui::theme(ui::Sys::Link);
        draw_row(s);
        draw_list(s);
        ui::key_hints(s, 231, t.dim, t.screen, t.key_a, on_grid_ ? "PLAY" : "SELECT", t.key_b, "BACK");
        menu_dirty_ = false;
      }
      header_.tick(millis(), ctx.power.status());
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      // B: from the grid back to the size's row, from there out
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
        on_grid_ = true;   // A on the size: into its grid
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

    int index_{-1};                   // the puzzle, in its size's list
    int n_{0}, cs_{0}, board_w_{0}, board_x_{0}, pairs_{0};
    int8_t end_of_[kMaxCells];        // the pair a number is, or -1
    uint8_t ends_[kLinkMaxPairs][2];
    int8_t owner_[kMaxCells];         // the pair a cell's line is (numbers too), or -1
    Lines lines_;
    std::vector<Lines> history_;      // before each stroke, for B
    Lines stroke_before_;
    bool stroking_{false};            // between A's press and its release (or a pause)
    int drawing_{-1};                 // the pair being drawn (A held), or -1
    int cx_{0}, cy_{0};
    Repeat key_[4];                   // up, down, left, right
    uint32_t started_{0}, paused_at_{0}, shown_secs_{0xffffffff};
    bool fill_hint_{false};           // all joined, cells left: shown under the board
    TFT_eSprite* board_spr_{nullptr};
    TFT_eSprite* num_spr_{nullptr};
    TFT_eSprite* modal_{nullptr};

    // result
    uint32_t time_ms_{0};
    uint32_t result_at_{0};
    bool result_drawn_{false};

    int pause_sel_{0};

    // The size's puzzle `index` (0-based), its lines cleared.
    void start_game(Context& ctx, int index) {
      TFT_eSPI& s = ctx.screen;
      const Spec& sp = spec(difficulty_);
      index_ = index;
      sel() = index;
      const LinkPuzzle& pz = sp.puzzles[index_];
      n_ = sp.n; cs_ = sp.cell; board_w_ = n_ * cs_;
      board_x_ = (SCREEN_W - board_w_) / 2;
      pairs_ = pz.pairs;
      memset(end_of_, -1, sizeof(end_of_));
      for (int i = 0; i < pairs_; i++) {
        ends_[i][0] = pz.ends[i][0];
        ends_[i][1] = pz.ends[i][1];
        end_of_[ends_[i][0]] = i;
        end_of_[ends_[i][1]] = i;
      }
      for (auto& p : lines_.path) p.clear();
      history_.clear();
      drawing_ = -1;
      stroking_ = false;
      fill_hint_ = false;
      cx_ = n_ / 2; cy_ = n_ / 2;
      update_owner();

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

    // "A DRAW  B UNDO  START PAUSE"; or, all joined with cells left, the rule
    void draw_hints(TFT_eSPI& s) {
      s.fillRect(0, kHintY - 1, SCREEN_W - 13, 10, colors::kBg);
      if (fill_hint_) {
        ui::text(s, "FILL EVERY CELL", board_x_ + board_w_ / 2, kHintY, colors::kFail, colors::kBg, 1, TC_DATUM);
        return;
      }
      struct { const char* text; bool key; } parts[] = {
        {"A", true}, {" DRAW  ", false}, {"B", true}, {" UNDO  ", false},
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

    void update_owner() {
      memset(owner_, -1, sizeof(owner_));
      for (int i = 0; i < pairs_; i++) {
        owner_[ends_[i][0]] = i;
        owner_[ends_[i][1]] = i;
        for (uint8_t c : lines_.path[i]) owner_[c] = i;
      }
    }

    bool joined(int i) const {
      auto& p = lines_.path[i];
      return p.size() >= 2 && end_of_[p.back()] == i && p.back() != p.front();
    }

    static int index_in(const std::vector<uint8_t>& p, int cell) {
      for (size_t k = 0; k < p.size(); k++) if (p[k] == cell) return (int)k;
      return -1;
    }

    // A pair's color as a cell's ground: a dim tint.
    uint16_t tint(int i) const { return ui::blend(ui::rgb(colors::kLines[i]), colors::kBoardBg, 56); }

    void draw_board(TFT_eSPI& s) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      int cs = cs_;
      g.fillSprite(colors::kBoardBg);
      // a cell with a line (or a number) tinted its pair's color
      for (int c = 0; c < n_ * n_; c++)
        if (owner_[c] >= 0 && (lines_.path[owner_[c]].size() >= 2 || end_of_[c] >= 0))
          g.fillRect((c % n_) * cs, (c / n_) * cs, cs, cs, tint(owner_[c]));
      for (int k = 1; k < n_; k++) {
        g.drawFastVLine(k * cs, 0, board_w_, colors::kGrid);
        g.drawFastHLine(0, k * cs, board_w_, colors::kGrid);
      }
      // the lines: thick, center to center
      int t = max(4, cs / 4);
      for (int i = 0; i < pairs_; i++) {
        auto& p = lines_.path[i];
        uint16_t col = ui::rgb(colors::kLines[i]);
        for (size_t k = 0; k < p.size(); k++) {
          int x = (p[k] % n_) * cs + cs / 2, y = (p[k] / n_) * cs + cs / 2;
          g.fillRect(x - t / 2, y - t / 2, t, t, col);
          if (k == 0) continue;
          int px = (p[k - 1] % n_) * cs + cs / 2, py = (p[k - 1] / n_) * cs + cs / 2;
          g.fillRect(min(x, px) - t / 2, min(y, py) - t / 2, abs(x - px) + t, abs(y - py) + t, col);
        }
      }
      // the numbers
      int r = cs * 3 / 8;
      for (int i = 0; i < pairs_; i++) {
        uint32_t hex = colors::kLines[i];
        int lum = ((hex >> 16) & 255) * 3 + ((hex >> 8) & 255) * 6 + (hex & 255);   // x10
        uint16_t fg = lum > 1300 ? ui::rgb(0x101010) : TFT_WHITE;
        char num[4];
        snprintf(num, sizeof(num), "%d", i + 1);
        for (int e = 0; e < 2; e++) {
          int c = ends_[i][e];
          int x = (c % n_) * cs + cs / 2, y = (c / n_) * cs + cs / 2;
          g.fillCircle(x, y, r, ui::rgb(hex));
          g.setTextSize(cs >= 32 && i < 9 ? 2 : 1);
          g.setTextDatum(MC_DATUM);
          g.setTextColor(fg);
          g.drawString(num, x + 1, y + 1, 1);
          g.setTextSize(1);
        }
      }
      // the cursor: white, in the line's color while drawing (2px)
      uint16_t cur = drawing_ >= 0 ? ui::rgb(colors::kLines[drawing_]) : TFT_WHITE;
      g.drawRect(cx_ * cs, cy_ * cs, cs + 1, cs + 1, cur);
      g.drawRect(cx_ * cs + 1, cy_ * cs + 1, cs - 1, cs - 1, cur);
      g.pushSprite(board_x_, kBoardY);
    }

    // A pressed on the cursor's cell: start a stroke there, if it has a
    // number or a line.
    void begin_stroke() {
      int c = cy_ * n_ + cx_;
      stroke_before_ = lines_;
      stroking_ = true;
      if (end_of_[c] >= 0) {
        int i = end_of_[c];
        lines_.path[i] = {(uint8_t)c};
        drawing_ = i;
      } else if (owner_[c] >= 0) {
        int i = owner_[c];
        auto& p = lines_.path[i];
        p.resize(index_in(p, c) + 1);
        drawing_ = i;
      }
      update_owner();
    }

    void end_stroke() {
      drawing_ = -1;
      if (!stroking_) return;
      stroking_ = false;
      if (!(lines_ == stroke_before_)) history_.push_back(stroke_before_);
    }

    // The cursor moving onto cell c with A held: the line drawn into it.
    // false: it can't go there (another pair's number).
    bool extend(int c) {
      int i = drawing_;
      auto& p = lines_.path[i];
      if (p.size() >= 2 && p[p.size() - 2] == c) {
        p.pop_back();                         // back over the line
      } else if (int k = index_in(p, c); k >= 0) {
        p.resize(k + 1);                      // onto its own line further back
      } else if (end_of_[c] >= 0) {
        if (end_of_[c] != i) return false;
        p.push_back(c);                       // its other number: joined
        drawing_ = -1;
      } else {
        if (owner_[c] >= 0) {                 // another line: cut it there
          auto& q = lines_.path[owner_[c]];
          q.resize(index_in(q, c));
        }
        p.push_back(c);
      }
      update_owner();
      return true;
    }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      draw_time(s);
      if (pressed(b.START, p.START)) {
        end_stroke();
        open_pause(s);
        return;
      }

      bool changed = false;
      if (pressed(b.A, p.A)) {
        begin_stroke();
        changed = true;
      } else if (!b.A && p.A) {
        changed = drawing_ >= 0;   // the cursor's color back to white
        end_stroke();
      }

      uint32_t now = millis();
      int dx = 0, dy = 0;
      if (key_[0].step(b.UP, now)) dy = -1;
      if (key_[1].step(b.DOWN, now)) dy = +1;
      if (key_[2].step(b.LEFT, now)) dx = -1;
      if (key_[3].step(b.RIGHT, now)) dx = +1;
      if (dx && dy) dy = 0;   // one step at a time: a line goes cell to cell
      int nx = constrain(cx_ + dx, 0, n_ - 1), ny = constrain(cy_ + dy, 0, n_ - 1);
      if (nx != cx_ || ny != cy_) {
        bool ok = true;
        if (drawing_ >= 0) ok = extend(ny * n_ + nx);
        if (ok) { cx_ = nx; cy_ = ny; changed = true; }
      }

      if (pressed(b.B, p.B) && drawing_ < 0 && !history_.empty()) {
        lines_ = history_.back();
        history_.pop_back();
        update_owner();
        sound_->sound_hold();
        changed = true;
      }

      if (!changed) return;
      draw_board(s);
      check_done(ctx);
    }

    void check_done(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      bool all_joined = true;
      for (int i = 0; i < pairs_; i++) all_joined &= joined(i);
      bool full = true;
      for (int c = 0; c < n_ * n_; c++) full &= owner_[c] >= 0 && (end_of_[c] >= 0 || lines_.path[owner_[c]].size() >= 2);
      bool hint = all_joined && !full;
      if (hint != fill_hint_) { fill_hint_ = hint; draw_hints(s); }
      if (!all_joined || !full) return;
      // solved
      end_stroke();
      time_ms_ = elapsed();
      Records::get().set_cleared(difficulty_, index_);
      result_at_ = millis() + 400;
      result_drawn_ = false;
      state_ = State::RESULT;
    }

    /* ---- pause and result ---- */

    static constexpr int kPauseW = 120, kPauseH = 100;
    static constexpr int kResultW = 180, kResultH = 104;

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
      char v[2][16];
      Records::format(time_ms_, v[0], 16);
      snprintf(v[1], 16, "%d", index_ + 1);
      static const char* const kLabels[2] = {"TIME", "PUZZLE"};
      for (int i = 0; i < 2; i++) {
        int y = 36 + i * 16;
        g.setTextDatum(TL_DATUM);
        g.setTextColor(colors::kLabel, colors::kBg);
        g.drawString(kLabels[i], 16, y, 1);
        g.setTextDatum(TR_DATUM);
        g.setTextColor(TFT_WHITE, colors::kBg);
        g.drawString(v[i], kResultW - 16, y, 1);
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

}  // namespace link
}  // namespace yomogame
