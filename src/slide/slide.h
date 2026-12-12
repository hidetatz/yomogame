#pragma once

// 15 PUZZLE: numbered tiles in a square with one gap; the D-pad moves a
// cursor, A slides the tile under it toward the gap (with the ones between,
// when the gap is further along its row or column). Put them
// in order, the gap last. "9" is 3x3, "15" 4x4; the clock starts at the
// first move, and the best time of each is kept in NVS ("slide"). START
// pauses, the tiles hidden.
//
// Drawn from the shell's task, in the look of the other built-in games.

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
namespace slide {

namespace colors {
constexpr uint16_t kBg      = ui::rgb(0x160d0c);   // the theme's screen
constexpr uint16_t kBoardBg = ui::rgb(0x0c0706);
constexpr uint16_t kAccent  = ui::rgb(0xf27a6b);
constexpr uint16_t kLabel   = ui::rgb(0xb08a84);   // the theme's dim
constexpr uint16_t kTitle   = ui::rgb(0xffe4e0);
// a tile's color: the row it belongs in
constexpr uint32_t kRows[4] = {0xe0604f, 0xd99a2b, 0x3fa36a, 0x3f7fd0};
}  // namespace colors

enum class Size : uint8_t { Nine, Fifteen };

struct Spec { const char* name; const char* about; int n, tile, gap, scale; };

inline const Spec& spec(Size s) {
  static const Spec v[2] = {
    {"9",  "3 x 3, TILES 1 TO 8",  3, 64, 5, 4},
    {"15", "4 x 4, TILES 1 TO 15", 4, 48, 4, 3},
  };
  return v[(int)s];
}

constexpr int kMaxN = 4;

// The best time of each size in ms (0: none yet), kept in NVS ("slide").
class Records {
  public:
    static Records& get() { static Records r; return r; }

    uint32_t best(Size s) { load(); return vals_[(int)s]; }

    bool record(Size s, uint32_t ms) {
      load();
      uint32_t& v = vals_[(int)s];
      if (v != 0 && ms >= v) return false;
      v = ms;
      Preferences p;
      if (p.begin("slide", false)) { p.putUInt(kKeys[(int)s], ms); p.end(); }
      return true;
    }

    // "1:23.45" ("---" for none)
    static void format(uint32_t ms, char* out, size_t n) {
      if (!ms) { snprintf(out, n, "---"); return; }
      snprintf(out, n, "%u:%02u.%02u", (unsigned)(ms / 60000), (unsigned)(ms / 1000 % 60), (unsigned)(ms % 1000 / 10));
    }

  private:
    static constexpr const char* kKeys[2] = {"best_9", "best_15"};
    uint32_t vals_[2]{};
    bool loaded_{false};

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("slide", true)) return;
      for (int i = 0; i < 2; i++) vals_[i] = p.getUInt(kKeys[i], 0);
      p.end();
    }
};

// The tiles: 1 .. n*n-1 by cell (row * n + col), 0 the gap.
struct Board {
  int n{4};
  uint8_t cell[kMaxN * kMaxN]{};

  bool solved() const {
    for (int i = 0; i < n * n - 1; i++)
      if (cell[i] != i + 1) return false;
    return true;
  }

  // A random order that can be solved (and isn't already).
  void shuffle(int size) {
    n = size;
    int cells = n * n;
    do {
      for (int i = 0; i < cells; i++) cell[i] = (i + 1) % cells;   // solved, the gap last
      for (int i = cells - 1; i > 0; i--) {
        int j = esp_random() % (i + 1);
        uint8_t t = cell[i]; cell[i] = cell[j]; cell[j] = t;
      }
      if (!solvable()) {   // swapping two tiles flips it
        int a = cell[0] ? 0 : 2, b = cell[1] ? 1 : 2;
        uint8_t t = cell[a]; cell[a] = cell[b]; cell[b] = t;
      }
    } while (solved());
  }

  // The usual test: the tiles' inversions, and on an even-wide board the
  // gap's row from the bottom.
  bool solvable() const {
    int inv = 0, cells = n * n, gap_row = 0;
    for (int i = 0; i < cells; i++) {
      if (!cell[i]) { gap_row = i / n; continue; }
      for (int j = i + 1; j < cells; j++)
        if (cell[j] && cell[j] < cell[i]) inv++;
    }
    if (n % 2) return inv % 2 == 0;
    int from_bottom = n - gap_row;   // 1 = the bottom row
    return (inv % 2 == 0) == (from_bottom % 2 == 1);
  }

  int gap() const {
    for (int i = 0; i < n * n; i++) if (!cell[i]) return i;
    return 0;
  }

  // Slides the tiles from cell `at` to the gap (in its row or column) one
  // cell toward it, `at` left the gap. Their cells before the move go in
  // from[] (nearest the gap first); returns how many, 0 if none could.
  int slide_from(int at, int* from, int* step_out = nullptr) {
    int g = gap(), step;
    if (at == g) return 0;
    if (at / n == g / n) step = at > g ? 1 : -1;
    else if (at % n == g % n) step = at > g ? n : -n;
    else return 0;
    int k = 0;
    for (int c = g; c != at; c += step) {
      cell[c] = cell[c + step];
      from[k++] = c + step;
    }
    cell[at] = 0;
    if (step_out) *step_out = step;
    return k;
  }

  // Slides the tile next to the gap in direction dir (0 up, 1 down, 2 left,
  // 3 right) into it; the cell it came from in *from. false if none is there.
  bool slide(int dir, int* from = nullptr) {
    int g = gap(), r = g / n, c = g % n, t;
    switch (dir) {
      case 0: if (r == n - 1) return false; t = g + n; break;   // the one below goes up
      case 1: if (r == 0) return false;     t = g - n; break;
      case 2: if (c == n - 1) return false; t = g + 1; break;
      default: if (c == 0) return false;    t = g - 1; break;
    }
    cell[g] = cell[t];
    cell[t] = 0;
    if (from) *from = t;
    return true;
  }
};

class SlideScene : public Scene {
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
      free_sprite(panel_);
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

    /* ---- setup screen (SameGame's) ---- */

    static constexpr int kRowX = 12, kRowY = 42;
    static constexpr int kChipW = 50, kChipH = 22, kChipGap = 5;
    static constexpr int kRowW = 180, kRowH = 38;
    static constexpr int kPanelW = 80, kPanelH = 168, kPanelX = SCREEN_W - 10 - kPanelW, kPanelY = 44;
    static constexpr int kIcon = 72;

    static inline Size size_ = Size::Fifteen;
    ui::Header header_;
    ui::KeyRepeat key_left_, key_right_;
    TFT_eSprite* row_{nullptr};
    TFT_eSprite* panel_{nullptr};
    int panel_key_{-1};
    bool menu_dirty_{true};

    void enter_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Slide);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Slide, nullptr);
      s.fillRect(kPanelX, kPanelY, kPanelW, kPanelH, colors::kBoardBg);
      s.drawRect(kPanelX, kPanelY, kPanelW, kPanelH, ui::blend(t.accent, t.screen, 90));
      ui::text(s, "BEST", kPanelX + 6, kPanelY + 10, t.dim, colors::kBoardBg, 1, ML_DATUM);
      ui::key_hints(s, 231, t.dim, t.screen, t.key_a, "PLAY", t.key_b, "BACK");
      if (!row_) row_ = make_sprite(s, kRowW, kRowH);
      if (!panel_) panel_ = make_sprite(s, kIcon, kIcon);
      panel_key_ = -1;
      menu_dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    void draw_menu(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Slide);
      if (row_) {
        TFT_eSprite& g = *row_;
        g.fillSprite(t.screen);
        ui::text(g, ">", 3, 5, t.accent, t.screen, 1, ML_DATUM);
        ui::text(g, "SIZE", kRowX, 5, t.accent, t.screen, 1, ML_DATUM);
        for (int i = 0; i < 2; i++) {
          int x = kRowX + i * (kChipW + kChipGap), y = 12;
          bool sel = i == (int)size_;
          uint16_t bg = sel ? t.accent : t.screen, fg = sel ? t.screen : t.fg;
          uint16_t edge = sel ? t.accent : ui::blend(t.accent, t.screen, 90);
          g.fillRect(x, y, kChipW, kChipH, bg);
          g.drawRect(x, y, kChipW, kChipH, edge);
          ui::text(g, spec((Size)i).name, x + kChipW / 2, y + kChipH / 2, fg, bg, 2, MC_DATUM);
        }
        g.pushSprite(0, kRowY - 2);
      }
      s.fillRect(kRowX, 90, kRowW - kRowX, 10, t.screen);
      ui::text(s, spec(size_).about, kRowX, 94, t.fg, t.screen, 1, ML_DATUM);
      char v[16];
      Records::format(Records::get().best(size_), v, sizeof(v));
      s.fillRect(kPanelX + 1, kPanelY + 17, kPanelW - 2, 14, colors::kBoardBg);
      ui::text(s, v, kPanelX + 6, kPanelY + 24, TFT_WHITE, colors::kBoardBg, 1, ML_DATUM);
    }

    void animate_menu(Context& ctx) {
      uint32_t ms = millis();
      header_.tick(ms, ctx.power.status());
      if (!panel_) return;
      ui::Anim a = ui::anim_at(ms);
      if (a.fall == panel_key_) return;
      panel_key_ = a.fall;
      panel_->fillSprite(colors::kBoardBg);
      ui::draw_icon(*panel_, ui::Sys::Slide, 0, 0, 3, 2, a, colors::kBoardBg);
      panel_->pushSprite(kPanelX + (kPanelW - kIcon) / 2, kPanelY + kPanelH - kIcon - 10);
    }

    // Non-null to leave (to the game-select screen).
    Scene* tick_menu(Context& ctx) {
      if (menu_dirty_) { draw_menu(ctx.screen); menu_dirty_ = false; }
      animate_menu(ctx);
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.A, p.A)) { sound_->sound_cursor(); start_game(ctx); return nullptr; }
      if (pressed(b.B, p.B)) return make_select_scene();
      uint32_t now = millis();
      int d = 0;
      if (key_left_.step(b.LEFT, now) != ui::KeyRepeat::None) d = -1;
      if (key_right_.step(b.RIGHT, now) != ui::KeyRepeat::None) d = +1;
      int to = (int)size_ + d;
      if (d && to >= 0 && to < 2) {
        size_ = (Size)to;
        sound_->sound_cursor();
        menu_dirty_ = true;
      }
      return nullptr;
    }

    /* ---- the game ---- */

    static constexpr int kBoardW = 212;   // 4 x 48 + 5 x 4, 3 x 64 + 4 x 5
    static constexpr int kBoardX = 6, kBoardY = (SCREEN_H - kBoardW) / 2;
    static constexpr int kSideX = kBoardX + kBoardW + 8;
    static constexpr int kSideW = kGameBatteryX - 2 - kSideX;
    static constexpr int kNumH = 10;
    static_assert(kSideW >= 40, "the side column too narrow for the time");

    Board board_;
    int moves_{0};
    int cur_{0};                // the cursor's cell
    uint32_t started_{0};       // 0: not yet (the first move starts the clock)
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

    const Spec& sp() const { return spec(size_); }

    void start_game(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      board_.shuffle(sp().n);
      moves_ = 0;
      started_ = 0;
      cur_ = board_.gap();
      if (!board_spr_) board_spr_ = make_sprite(s, kBoardW, kBoardW);
      if (!num_spr_) num_spr_ = make_sprite(s, kSideW, kNumH);
      screen_area::use(s);
      s.fillScreen(colors::kBg);
      ui::text(s, "TIME", kSideX, kBoardY + 4, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "MOVES", kSideX, kBoardY + 40, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "BEST", kSideX, kBoardY + 76, colors::kLabel, colors::kBg, 1, TL_DATUM);
      char v[16];
      uint32_t best = Records::get().best(size_);
      if (best) snprintf(v, sizeof(v), "%u:%02u", (unsigned)(best / 60000), (unsigned)(best / 1000 % 60));
      else snprintf(v, sizeof(v), "---");
      ui::text(s, v, kSideX, kBoardY + 89, TFT_WHITE, colors::kBg, 1, TL_DATUM);
      ui::text(s, "A", kSideX, kBoardY + kBoardW - 30, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "MOVE", kSideX + 9, kBoardY + kBoardW - 30, colors::kLabel, colors::kBg, 1, TL_DATUM);
      ui::text(s, "START", kSideX, kBoardY + kBoardW - 18, colors::kAccent, colors::kBg, 1, TL_DATUM);
      ui::text(s, "PAUSE", kSideX, kBoardY + kBoardW - 8, colors::kLabel, colors::kBg, 1, TL_DATUM);
      draw_board(s);
      shown_secs_ = 0xffffffff;
      draw_time(s);
      draw_value(s, moves_, kBoardY + 52);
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
      draw_digits_at(s, buf, kBoardY + 16);
    }

    int cell_pos(float i) const { return sp().gap + (int)(i * (sp().tile + sp().gap)); }

    // Digits in the built-in 5x7 face at `scale`, centered on (cx, cy).
    static void draw_big_digits(TFT_eSprite& g, const char* s, int cx, int cy, int scale, uint16_t color) {
      int n = strlen(s), adv = 6 * scale, w = n * adv - scale, h = 7 * scale;
      int x0 = cx - w / 2, y0 = cy - h / 2;
      for (int i = 0; i < n; i++) {
        const unsigned char* glyph = &::font[(unsigned char)s[i] * 5];   // TFT_eSPI's GLCD face, by columns
        for (int col = 0; col < 5; col++) {
          uint8_t bits = pgm_read_byte(glyph + col);
          for (int row = 0; row < 7; row++)
            if (bits & (1 << row)) g.fillRect(x0 + i * adv + col * scale, y0 + row * scale, scale, scale, color);
        }
      }
    }

    void draw_tile(TFT_eSprite& g, int x, int y, int v) {
      int t = sp().tile;
      int home_row = (v - 1) / sp().n;
      uint16_t base = ui::rgb(colors::kRows[home_row]);
      g.fillRoundRect(x, y, t, t, 5, base);
      g.drawFastHLine(x + 4, y + 1, t - 8, ui::blend(TFT_WHITE, base, 70));   // a light top edge
      char num[4];
      snprintf(num, sizeof(num), "%d", v);
      draw_big_digits(g, num, x + t / 2, y + t / 2, sp().scale, TFT_WHITE);
    }

    void draw_ground(TFT_eSprite& g) {
      g.fillSprite(colors::kBoardBg);
      int n = sp().n, t = sp().tile;
      for (int i = 0; i < n * n; i++)
        g.drawRoundRect(cell_pos(i % n), cell_pos(i / n), t, t, 5, ui::rgb(0x241614));
    }

    // A white frame around the cursor's cell.
    void draw_cursor(TFT_eSprite& g) {
      int n = sp().n, t = sp().tile, x = cell_pos(cur_ % n), y = cell_pos(cur_ / n);
      g.drawRoundRect(x - 2, y - 2, t + 4, t + 4, 7, TFT_WHITE);
      g.drawRoundRect(x - 1, y - 1, t + 2, t + 2, 6, TFT_WHITE);
    }

    // The tiles and the cursor; hidden: neither (the pause).
    void draw_board(TFT_eSPI& s, bool hidden = false) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      draw_ground(g);
      int n = sp().n;
      if (!hidden) {
        for (int i = 0; i < n * n; i++)
          if (board_.cell[i]) draw_tile(g, cell_pos(i % n), cell_pos(i / n), board_.cell[i]);
        draw_cursor(g);
      }
      g.pushSprite(kBoardX, kBoardY);
    }

    // The k tiles that were in from[] sliding one cell (-step) to where they
    // are now (~70ms).
    void animate(TFT_eSPI& s, const int* from, int k, int step) {
      if (!board_spr_) return;
      TFT_eSprite& g = *board_spr_;
      int n = sp().n;
      bool moving[kMaxN * kMaxN] = {};
      for (int i = 0; i < k; i++) moving[from[i] - step] = true;
      const uint32_t kMs = 70;
      uint32_t t0 = millis();
      for (;;) {
        uint32_t t = millis() - t0;
        if (t >= kMs) break;
        float f = (float)t / kMs;
        f = 1 - (1 - f) * (1 - f);
        draw_ground(g);
        for (int i = 0; i < n * n; i++)
          if (board_.cell[i] && !moving[i]) draw_tile(g, cell_pos(i % n), cell_pos(i / n), board_.cell[i]);
        for (int i = 0; i < k; i++) {
          int a = from[i], b = from[i] - step;
          float c = (a % n) + ((b % n) - (a % n)) * f, r = (a / n) + ((b / n) - (a / n)) * f;
          draw_tile(g, cell_pos(c), cell_pos(r), board_.cell[b]);
        }
        draw_cursor(g);
        g.pushSprite(kBoardX, kBoardY);
      }
    }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      draw_time(s);
      if (pressed(b.START, p.START)) { open_pause(s); return; }
      uint32_t now = millis();
      int n = sp().n, r = cur_ / n, c = cur_ % n;
      int dr = 0, dc = 0;
      if (key_[0].step(b.UP, now)) dr = -1;
      if (key_[1].step(b.DOWN, now)) dr = 1;
      if (key_[2].step(b.LEFT, now)) dc = -1;
      if (key_[3].step(b.RIGHT, now)) dc = 1;
      if (dr || dc) {
        int nr = constrain(r + dr, 0, n - 1), nc = constrain(c + dc, 0, n - 1);
        if (nr * n + nc != cur_) { cur_ = nr * n + nc; draw_board(s); }
      }
      if (!pressed(b.A, p.A)) return;
      int from[kMaxN], step = 0;
      int k = board_.slide_from(cur_, from, &step);
      if (!k) return;   // not in the gap's row or column
      if (!started_) started_ = millis();
      moves_ += k;
      sound_->sound_cursor();
      animate(s, from, k, step);
      draw_board(s);
      draw_value(s, moves_, kBoardY + 52);
      draw_time(s);
      if (board_.solved()) {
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
      modal_->pushSprite(kBoardX + (kBoardW - modal_->width()) / 2, kBoardY + (kBoardW - modal_->height()) / 2);
    }

    void open_pause(TFT_eSPI& s) {
      sound_->sound_pause();
      paused_at_ = millis();
      pause_sel_ = 0;
      draw_board(s, true);   // the tiles hidden: no planning on a stopped clock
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

}  // namespace slide
}  // namespace yomogame
