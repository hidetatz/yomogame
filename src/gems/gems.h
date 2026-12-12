#pragma once

// GEMS: an n x n board in n colored regions hides n gems, one in each row,
// column and region, no two touching (diagonals too). Each puzzle has one
// answer (tools/gems_gen.cpp made and checked them: gems_puzzles.h).
//
// The cursor moves with the D-pad; A says a gem is there: right, it shows
// (the cells it rules out dotted); wrong, the cell is crossed out red and
// it's a miss, three of which end the game. B puts (or takes off) a cross
// of one's own as a note, and held, does the same to each cell the cursor
// moves onto. START pauses.
//
// EASY 6x6, NORMAL 7x7, HARD 8x8: the setup screen shows the chosen size's
// puzzles as a grid of numbers to start one from, those cleared lit (kept in
// NVS, "gems"). Drawn from the shell's task, in the look of LINK.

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

#include "gems_puzzles.h"

namespace yomogame {
namespace gems {

namespace colors {
constexpr uint16_t kBg      = ui::rgb(0x0b140e);   // the theme's screen
constexpr uint16_t kBoardBg = ui::rgb(0x060a07);
constexpr uint16_t kGrid    = ui::rgb(0x1b2a20);
constexpr uint16_t kAccent  = ui::rgb(0x52d68a);
constexpr uint16_t kLabel   = ui::rgb(0x86ab92);   // the theme's dim
constexpr uint16_t kTitle   = ui::rgb(0xe0ffe9);
constexpr uint16_t kFail    = ui::rgb(0xff8aa0);
constexpr uint16_t kMiss    = ui::rgb(0xff3b4a);   // a wrong guess's cross
constexpr uint16_t kEdge    = ui::rgb(0x060a07);   // between regions
// a region's color, by number
constexpr uint32_t kRegions[8] = {
  0xc9574f, 0xd9853a, 0xc9a53a, 0x5aa65a, 0x3f9fa8, 0x4f78c9, 0x8a5fc9, 0xc95f9f,
};
}  // namespace colors

enum class Difficulty : uint8_t { Easy, Normal, Hard };

struct Spec {
  const char* name;
  const char* about;
  int n, cell;
  const uint8_t* puzzles;   // `stride` bytes each
  int stride, count;
};

#define GEMS_SPEC(arr) &arr[0][0], (int)sizeof(arr[0]), (int)(sizeof(arr) / sizeof(arr[0]))
inline const Spec& spec(Difficulty d) {
  static const Spec s[3] = {
    {"EASY",   "6 x 6", 6, 33, GEMS_SPEC(kGemsEasy)},
    {"NORMAL", "7 x 7", 7, 28, GEMS_SPEC(kGemsNormal)},
    {"HARD",   "8 x 8", 8, 25, GEMS_SPEC(kGemsHard)},
  };
  return s[(int)d];
}
#undef GEMS_SPEC

constexpr int kMaxN = 8, kMaxCells = kMaxN * kMaxN;
constexpr int kLives = 3;

// Which puzzles of each size are cleared (a bit each), kept in NVS ("gems").
class Records {
  public:
    static constexpr int kMaxPuzzles = 1024;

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
      if (p.begin("gems", false)) { p.putBytes(kKeys[(int)d], bits_[(int)d], sizeof(bits_[0])); p.end(); }
    }

  private:
    static constexpr const char* kKeys[3] = {"clr_easy", "clr_normal", "clr_hard"};
    uint8_t bits_[3][kMaxPuzzles / 8]{};
    bool loaded_{false};

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("gems", true)) return;
      for (int i = 0; i < 3; i++) p.getBytes(kKeys[i], bits_[i], sizeof(bits_[0]));
      p.end();
    }
};

class GemsScene : public Scene {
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
    static_assert(sizeof(kGemsEasy) / sizeof(kGemsEasy[0]) <= Records::kMaxPuzzles &&
                  sizeof(kGemsNormal) / sizeof(kGemsNormal[0]) <= Records::kMaxPuzzles &&
                  sizeof(kGemsHard) / sizeof(kGemsHard[0]) <= Records::kMaxPuzzles, "more puzzles than cleared bits");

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
      const ui::Theme& t = ui::theme(ui::Sys::Gems);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Gems, nullptr);
      if (!row_) row_ = make_sprite(s, kRowW, kRowH);
      if (!list_spr_) list_spr_ = make_sprite(s, kListW, kListH);
      list_top_ = max(0, sel() / kListCols - kListRows / 2);
      menu_dirty_ = true;
      for (auto& k : key_menu_) k = Repeat();
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    void draw_row(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Gems);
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
      ui::text(g, sp.about, tx, 17, t.fg, t.screen, 1, ML_DATUM);
      snprintf(v, sizeof(v), "%d/%d", Records::get().cleared_count(difficulty_, sp.count), sp.count);
      ui::text(g, v, tx, 29, t.dim, t.screen, 1, ML_DATUM);
      g.pushSprite(0, kRowY - 2);
    }

    void draw_list(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Gems);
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
        const ui::Theme& t = ui::theme(ui::Sys::Gems);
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
    static constexpr int kHintY = 230;
    static constexpr int kNumW = 48, kNumH = 10;

    // what a cell shows
    enum Mark : uint8_t { None, Cross, Miss, Gem };

    int index_{-1};
    int n_{0}, cs_{0}, board_w_{0}, board_x_{0};
    uint8_t region_[kMaxCells];
    uint8_t answer_[kMaxN];       // the gem's column, by row
    Mark mark_[kMaxCells];
    int found_{0}, misses_{0};
    int cx_{0}, cy_{0};
    int8_t painting_{-1};         // B held: 1 crossing cells, 0 clearing them, -1 not held
    Repeat key_[4];
    uint32_t started_{0}, paused_at_{0}, shown_secs_{0xffffffff};
    TFT_eSprite* board_spr_{nullptr};
    TFT_eSprite* num_spr_{nullptr};
    TFT_eSprite* modal_{nullptr};
    uint32_t time_ms_{0};
    bool cleared_{false};
    uint32_t result_at_{0};
    bool result_drawn_{false};
    int pause_sel_{0};

    void start_game(Context& ctx, int index) {
      TFT_eSPI& s = ctx.screen;
      const Spec& sp = spec(difficulty_);
      index_ = index;
      sel() = index;
      n_ = sp.n; cs_ = sp.cell; board_w_ = n_ * cs_;
      board_x_ = (SCREEN_W - board_w_) / 2;
      const uint8_t* pz = sp.puzzles + index_ * sp.stride;
      auto nib = [&](int i) { return (pz[i / 2] >> (i % 2 * 4)) & 15; };
      for (int c = 0; c < n_ * n_; c++) region_[c] = nib(c);
      for (int r = 0; r < n_; r++) answer_[r] = nib(n_ * n_ + r);
      memset(mark_, None, sizeof(mark_));
      found_ = misses_ = 0;
      painting_ = -1;
      cx_ = n_ / 2; cy_ = n_ / 2;

      free_sprite(board_spr_);
      board_spr_ = make_sprite(s, board_w_ + 1, board_w_ + 1);
      if (!num_spr_) num_spr_ = make_sprite(s, kNumW, kNumH);

      screen_area::use(s);
      s.fillScreen(colors::kBg);
      draw_frame(s);
      ui::text(s, "TIME", board_x_, kTopY, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "NO.", board_x_ + board_w_ - 24 - 4, kTopY, colors::kLabel, colors::kBg, 1, TR_DATUM);
      draw_number(s, index_ + 1, board_x_ + board_w_, kTopY - 1, 24, true);
      draw_lives(s);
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
      s.drawRect(board_x_ - 2, kBoardY - 2, board_w_ + 5, board_w_ + 5, colors::kAccent);
    }

    void draw_hints(TFT_eSPI& s) {
      s.fillRect(0, kHintY - 1, SCREEN_W - 13, 10, colors::kBg);
      struct { const char* text; bool key; } parts[] = {
        {"A", true}, {" GEM  ", false}, {"B", true}, {" MARK  ", false},
        {"START", true}, {" PAUSE", false}};
      int w = 0;
      for (auto& p : parts) w += s.textWidth(p.text, 1);
      int x = board_x_ + (board_w_ - w) / 2;
      for (auto& p : parts) {
        ui::text(s, p.text, x, kHintY, p.key ? colors::kAccent : colors::kLabel, colors::kBg, 1, TL_DATUM);
        x += s.textWidth(p.text, 1);
      }
    }

    // A gem: a faceted diamond, w wide, centered on (cx, cy).
    static void draw_gem(TFT_eSPI& g, int cx, int cy, int w, uint16_t body, uint16_t shine) {
      int h = w * 4 / 5, top = cy - h / 2, crown = h / 3;
      int x0 = cx - w / 2, x1 = cx + w / 2;
      // the crown (a trapezoid) and the pavilion (a triangle)
      g.fillTriangle(x0 + w / 4, top, x1 - w / 4, top, x0, top + crown, body);
      g.fillTriangle(x1 - w / 4, top, x1, top + crown, x0, top + crown, body);
      g.fillTriangle(x0, top + crown, x1, top + crown, cx, top + h, body);
      // facets
      g.drawLine(x0, top + crown, x1, top + crown, shine);
      g.drawLine(cx - w / 8, top + crown, cx, top + h, shine);
      g.fillTriangle(x0 + w / 4, top + 1, cx, top + 1, x0 + w / 8 + 1, top + crown - 1, shine);
    }

    // A heart, 13 wide, 11 tall, its top's middle at (cx, top).
    static void draw_heart(TFT_eSPI& g, int cx, int top, uint16_t col) {
      g.fillCircle(cx - 3, top + 3, 3, col);
      g.fillCircle(cx + 3, top + 3, 3, col);
      g.fillTriangle(cx - 6, top + 4, cx + 6, top + 4, cx, top + 10, col);
    }

    // The lives left: three hearts at the top's middle, a lost one dim (the
    // time's digits end 30 + 48 px in).
    void draw_lives(TFT_eSPI& s) {
      int x = board_x_ + board_w_ / 2 - 12;   // 6x6: from 81, clear of the time (to 78)
      s.fillRect(x - 7, kTopY - 3, 47, 13, colors::kBg);
      for (int i = 0; i < kLives; i++)
        draw_heart(s, x + i * 16, kTopY - 2, i < kLives - misses_ ? colors::kMiss : colors::kGrid);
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

    bool is_gem(int c) const { return answer_[c / n_] == c % n_; }

    // A cell no gem can be in, from the gems found: their rows, columns,
    // regions and neighbors.
    bool ruled_out(int c) const {
      int r = c / n_, col = c % n_;
      for (int i = 0; i < n_ * n_; i++) {
        if (mark_[i] != Gem || i == c) continue;
        int gr = i / n_, gc = i % n_;
        if (gr == r || gc == col || region_[i] == region_[c]) return true;
        if (abs(gr - r) <= 1 && abs(gc - col) <= 1) return true;
      }
      return false;
    }

    void draw_cross(TFT_eSprite& g, int x, int y, int size, uint16_t col) {
      int m = cs_ / 2 - size / 2, x0 = x + m, y0 = y + m, x1 = x0 + size, y1 = y0 + size;
      for (int k = -1; k <= 1; k++) {
        g.drawLine(x0 + k, y0, x1 + k, y1, col);
        g.drawLine(x0 + k, y1, x1 + k, y0, col);
      }
    }

    void draw_board(TFT_eSPI& s) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      int cs = cs_;
      g.fillSprite(colors::kEdge);
      for (int c = 0; c < n_ * n_; c++) {
        int x = (c % n_) * cs, y = (c / n_) * cs;
        uint32_t hex = colors::kRegions[region_[c]];
        uint16_t base = ui::rgb(hex);
        g.fillRect(x + 1, y + 1, cs - 1, cs - 1, base);
        // the borders: a thin line inside a region, thick between two
        uint16_t thin = ui::blend(colors::kEdge, base, 70);
        if (c % n_ && region_[c - 1] == region_[c]) g.drawFastVLine(x, y + 1, cs - 1, thin);
        else g.drawFastVLine(x + 1, y + 1, cs - 1, colors::kEdge);
        if (c / n_ && region_[c - n_] == region_[c]) g.drawFastHLine(x + 1, y, cs - 1, thin);
        else g.drawFastHLine(x + 1, y + 1, cs - 1, colors::kEdge);
        switch (mark_[c]) {
          case Gem:   draw_gem(g, x + cs / 2 + 1, y + cs / 2 + 1, cs * 3 / 5, TFT_WHITE, ui::rgb(0xbfe9ff)); break;
          case Miss:  draw_cross(g, x + 1, y + 1, cs / 2, colors::kMiss); break;
          case Cross: draw_cross(g, x + 1, y + 1, cs / 3, ui::blend(TFT_WHITE, base, 170)); break;
          default:
            if (ruled_out(c)) g.fillCircle(x + cs / 2 + 1, y + cs / 2 + 1, 2, ui::blend(TFT_BLACK, base, 110));
            break;
        }
      }
      // the cursor: white, 2px
      int x = cx_ * cs, y = cy_ * cs;
      g.drawRect(x, y, cs + 1, cs + 1, TFT_WHITE);
      g.drawRect(x + 1, y + 1, cs - 1, cs - 1, TFT_WHITE);
      g.pushSprite(board_x_, kBoardY);
    }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      draw_time(s);
      if (pressed(b.START, p.START)) { open_pause(s); return; }

      bool changed = false;
      uint32_t now = millis();
      int dx = 0, dy = 0;
      if (key_[0].step(b.UP, now)) dy = -1;
      if (key_[1].step(b.DOWN, now)) dy = +1;
      if (key_[2].step(b.LEFT, now)) dx = -1;
      if (key_[3].step(b.RIGHT, now)) dx = +1;
      int nx = constrain(cx_ + dx, 0, n_ - 1), ny = constrain(cy_ + dy, 0, n_ - 1);
      if (nx != cx_ || ny != cy_) { cx_ = nx; cy_ = ny; changed = true; }

      int c = cy_ * n_ + cx_;
      if (!b.B) painting_ = -1;
      if (pressed(b.B, p.B)) {
        // the press decides for the hold: off a cross clears, else crosses
        painting_ = mark_[c] == Cross ? 0 : 1;
        if (mark_[c] == None || mark_[c] == Cross) {
          mark_[c] = painting_ ? Cross : None;
          sound_->sound_cursor();
          changed = true;
        }
      } else if (painting_ >= 0 && changed) {   // changed so far: the cursor moved
        Mark want = painting_ ? Cross : None;
        if ((mark_[c] == None || mark_[c] == Cross) && mark_[c] != want) {
          mark_[c] = want;
          changed = true;
        }
      }
      if (pressed(b.A, p.A) && mark_[c] == None) {
        if (is_gem(c)) {
          mark_[c] = Gem;
          found_++;
          // the notes in cells it rules out: no longer needed
          for (int i = 0; i < n_ * n_; i++)
            if (mark_[i] == Cross && ruled_out(i)) mark_[i] = None;
          if (found_ < n_) sound_->sound_clear_lines_123();
        } else {
          mark_[c] = Miss;
          misses_++;
          sound_->sound_cancel();
          draw_lives(s);
        }
        changed = true;
      }

      if (!changed) return;
      draw_board(s);
      if (found_ == n_ || misses_ >= kLives) finish(found_ == n_);
    }

    void finish(bool cleared) {
      cleared_ = cleared;
      time_ms_ = elapsed();
      if (cleared) Records::get().set_cleared(difficulty_, index_);
      result_at_ = millis() + 500;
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
        started_ += millis() - paused_at_;
        painting_ = -1;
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
      g.setTextColor(cleared_ ? colors::kAccent : colors::kFail, colors::kBg);
      g.drawString(cleared_ ? "CLEAR!" : "GAME OVER", kResultW / 2, 10, 1);
      g.setTextSize(1);
      char v[2][16];
      unsigned secs = time_ms_ / 1000;
      snprintf(v[0], 16, "%u:%02u", secs / 60, secs % 60);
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
        {"A", true}, {cleared_ ? " NEXT   " : " RETRY   ", false}, {"B", true}, {" MENU", false}};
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
        if (cleared_) sound_->sound_success();
        else sound_->sound_fail();
        s.fillRect(0, kHintY - 1, SCREEN_W - 13, 10, colors::kBg);
        draw_result(s);
        return;
      }
      const Spec& sp = spec(difficulty_);
      if (pressed(b.A, p.A)) {
        sound_->sound_cursor();
        if (!cleared_) start_game(ctx, index_);
        else if (index_ + 1 < sp.count) start_game(ctx, index_ + 1);
        else enter_menu(ctx);
      } else if (pressed(b.B, p.B)) { sound_->sound_cancel(); enter_menu(ctx); }
    }
};

}  // namespace gems
}  // namespace yomogame
