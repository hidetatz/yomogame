#pragma once

// KOIKOI: the hanafuda game for two, against the CPU or another yomogame
// over the radio (koikoi_link.h). The rules and the CPU: koikoi_rules.h;
// the cards' drawings: koikoi_cards.h.
//
// The setup screen chooses VS CPU or VS LINK and 3, 6 or 12 months (over
// the link the host's months count). In play: LEFT/RIGHT choose a hand card
// (the field cards it would take outlined), A plays it; when it, or the
// drawn card, could take either of two, LEFT/RIGHT and A choose which.
// A new yaku asks STOP or KOI-KOI. START: a menu (resume, quit).
//
// The whole picture is drawn into a sprite the size of the play area and
// sent at once whenever something changes. Results against the CPU (won,
// lost, drawn games) are kept in NVS ("koikoi").

#include <Arduino.h>
#include <Preferences.h>
#include <TFT_eSPI.h>

#include <audio.h>
#include <input.h>

#include "../board.h"
#include "../battery_badge.h"
#include "../menu_ui.h"
#include "../scene.h"
#include "../jp_text.h"
#include "../screen_area.h"
#include "../tetris/tetris_sound.h"

#include "koikoi_cards.h"
#include "koikoi_link.h"
#include "koikoi_rules.h"

namespace yomogame {
namespace koikoi {

namespace colors {
constexpr uint16_t kBg     = ui::rgb(0x14240f);   // a green baize
constexpr uint16_t kFelt   = ui::rgb(0x1c3315);
constexpr uint16_t kAccent = ui::rgb(0xd94f6b);
constexpr uint16_t kLabel  = ui::rgb(0xa9bf9c);
constexpr uint16_t kTitle  = ui::rgb(0xfff0f3);
constexpr uint16_t kSelect = ui::rgb(0xffd23f);   // the chosen card's outline
constexpr uint16_t kMatch  = ui::rgb(0x7fd6ff);   // the cards it would take
constexpr uint16_t kFlash  = ui::rgb(0xffffff);   // cards that just moved
constexpr uint16_t kModal  = ui::rgb(0x101a0c);
}  // namespace colors

// Games against the CPU: won, lost, drawn (NVS "koikoi").
class Records {
  public:
    static Records& get() { static Records r; return r; }
    // level: 0 normal, 1 easy; k: 0 won, 1 lost, 2 drawn
    uint32_t get(int level, int k) { load(); return v_[level][k]; }
    void add(int level, int k) {
      load();
      v_[level][k]++;
      Preferences p;
      if (p.begin("koikoi", false)) { p.putUInt(kKeys[level][k], v_[level][k]); p.end(); }
    }
  private:
    static constexpr const char* kKeys[2][3] = {{"won", "lost", "drawn"}, {"e_won", "e_lost", "e_drawn"}};
    uint32_t v_[2][3]{};
    bool loaded_{false};
    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("koikoi", true)) return;
      for (int l = 0; l < 2; l++)
        for (int i = 0; i < 3; i++) v_[l][i] = p.getUInt(kKeys[l][i], 0);
      p.end();
    }
};

class KoikoiScene : public Scene {
  public:
    void enter(Context& ctx) override {
      sound_ = new Sound(ctx.audio);
      sound_->begin();
      enter_menu(ctx);
    }

    Scene* tick(Context& ctx) override {
      switch (state_) {
        case State::MENU:      if (Scene* s = tick_menu(ctx)) return s; break;
        case State::SEARCHING: tick_searching(ctx); break;
        case State::PLAYING:   tick_playing(ctx); break;
      }
      return this;
    }

    void exit(Context& ctx) override {
      koikoi_link::end();
      free_sprite(canvas_);
      free_sprite(icon_);
      ctx.audio.set_source(nullptr, nullptr);
      vTaskDelay(pdMS_TO_TICKS(30));   // the audio task may be in Sound's fill() a moment more
      delete sound_; sound_ = nullptr;
      screen_area::use(ctx.screen);
    }

    bool shell_draws_battery() override { return false; }   // the play screen is full enough without it
    uint16_t overlay_bg() override { return colors::kBg; }

  private:
    enum class State { MENU, SEARCHING, PLAYING };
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

    /* ---- setup screen: VS CPU or LINK, the months, START ---- */

    static constexpr int kIcon = 96;
    static constexpr int kIconX = 20, kIconY = 60;
    static constexpr int kInfoX = 136;
    static constexpr int kMonthsOf[3] = {3, 6, 12};

    static inline int mode_ = 0;      // 0 CPU, 1 link
    static inline int months_ = 0;    // into kMonthsOf (3 months at first)
    static inline int level_ = 0;     // the CPU: 0 normal, 1 easy
    static inline int first_ = 0;     // VS CPU: 0 I deal first (and play first), 1 the CPU does
    static inline int row_ = 0;       // the setup's focus: 0 mode, 1 level, 2 first (both VS CPU only), 3 months
    ui::Header header_;
    TFT_eSprite* icon_{nullptr};
    int icon_key_{-1};
    bool menu_dirty_{true};
    ui::KeyRepeat key_l_, key_r_;

    void enter_menu(Context& ctx) {
      koikoi_link::end();
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Koikoi);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Koikoi, nullptr);
      ui::key_hints(s, 231, t.dim, t.screen, t.key_a, "START", t.key_b, "BACK");
      if (!icon_) icon_ = make_sprite(s, kIcon, kIcon);
      icon_key_ = -1;
      menu_dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::MENU;
    }

    void chips(TFT_eSPI& s, int y, const char* label, const char* const* names, int n, int sel, bool focus, int w) {
      const ui::Theme& t = ui::theme(ui::Sys::Koikoi);
      s.fillRect(kInfoX - 10, y, SCREEN_W - 13 - kInfoX + 10, 36, t.screen);
      if (focus) ui::text(s, ">", kInfoX - 9, y + 4, t.accent, t.screen, 1, ML_DATUM);
      ui::text(s, label, kInfoX, y + 4, focus ? t.accent : t.dim, t.screen, 1, ML_DATUM);
      for (int i = 0; i < n; i++) {
        int x = kInfoX + i * (w + 4), yy = y + 12;
        bool on = i == sel;
        uint16_t bg = on ? (focus ? t.accent : ui::blend(t.accent, t.screen, 70)) : t.screen;
        uint16_t fg = on ? (focus ? t.screen : t.title) : t.fg;
        s.fillRect(x, yy, w, 22, bg);
        s.drawRect(x, yy, w, 22, on ? bg : ui::blend(t.accent, t.screen, 90));
        ui::text(s, names[i], x + w / 2, yy + 11, fg, bg, 1, MC_DATUM);
      }
    }

    void draw_menu(TFT_eSPI& s) {
      const ui::Theme& t = ui::theme(ui::Sys::Koikoi);
      static const char* const kModes[2] = {"VS CPU", "VS LINK"};
      static const char* const kMonths[3] = {"3", "6", "12"};
      static const char* const kLevels[2] = {"NORMAL", "EASY"};
      static const char* const kFirst[2] = {"FIRST", "SECOND"};
      chips(s, 36, "MODE", kModes, 2, mode_, row_ == 0, 60);
      if (mode_ == 0) {
        chips(s, 72, "CPU", kLevels, 2, level_, row_ == 1, 60);
        chips(s, 108, "YOU PLAY", kFirst, 2, first_, row_ == 2, 60);
      } else {
        s.fillRect(kInfoX - 10, 72, SCREEN_W - 13 - kInfoX + 10, 72, t.screen);
      }
      chips(s, 144, "MONTHS", kMonths, 3, months_, row_ == 3, 38);
      s.fillRect(kInfoX - 10, 180, SCREEN_W - 13 - kInfoX + 10, 44, t.screen);
      if (mode_ == 0) {
        char v[32];
        Records& r = Records::get();
        ui::text(s, level_ ? "VS CPU (EASY)" : "VS CPU", kInfoX, 184, t.dim, t.screen, 1, TL_DATUM);
        snprintf(v, sizeof(v), "WON %u  LOST %u", (unsigned)r.get(level_, 0), (unsigned)r.get(level_, 1));
        ui::text(s, v, kInfoX, 197, TFT_WHITE, t.screen, 1, TL_DATUM);
        snprintf(v, sizeof(v), "DRAWN %u", (unsigned)r.get(level_, 2));
        ui::text(s, v, kInfoX, 210, TFT_WHITE, t.screen, 1, TL_DATUM);
      } else {
        ui::text(s, "WITH ANOTHER YOMOGAME", kInfoX, 184, t.dim, t.screen, 1, TL_DATUM);
        ui::text(s, "NEARBY, ON KOIKOI TOO", kInfoX, 197, t.dim, t.screen, 1, TL_DATUM);
      }
    }

    Scene* tick_menu(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      uint32_t ms = millis();
      if (menu_dirty_) { draw_menu(s); menu_dirty_ = false; }
      header_.tick(ms, ctx.power.status());
      if (icon_) {
        ui::Anim a = ui::anim_at(ms);
        if (a.fall != icon_key_) {
          icon_key_ = a.fall;
          const ui::Theme& t = ui::theme(ui::Sys::Koikoi);
          icon_->fillSprite(t.screen);
          ui::draw_icon(*icon_, ui::Sys::Koikoi, 0, 0, 2, 1, a, t.screen);
          icon_->pushSprite(kIconX, kIconY);
        }
      }
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.B, p.B)) return make_select_scene();
      if (pressed(b.A, p.A)) {
        sound_->sound_cursor();
        if (mode_ == 0) start_cpu(ctx);
        else start_search(ctx);
        return nullptr;
      }
      int dr = pressed(b.DOWN, p.DOWN) - pressed(b.UP, p.UP);
      int dx = 0;
      if (key_l_.step(b.LEFT, ms) != ui::KeyRepeat::None) dx = -1;
      if (key_r_.step(b.RIGHT, ms) != ui::KeyRepeat::None) dx = 1;
      bool moved = false;
      if (dr) {
        int r = row_ + dr;
        if (mode_ == 1) while (r == 1 || r == 2) r += dr;   // no level or first for VS LINK
        if (r >= 0 && r <= 3) { row_ = r; moved = true; }
      }
      if (dx) {
        if (row_ == 0 && mode_ + dx >= 0 && mode_ + dx <= 1) { mode_ += dx; moved = true; }
        if (row_ == 1 && level_ + dx >= 0 && level_ + dx <= 1) { level_ += dx; moved = true; }
        if (row_ == 2 && first_ + dx >= 0 && first_ + dx <= 1) { first_ += dx; moved = true; }
        if (row_ == 3 && months_ + dx >= 0 && months_ + dx <= 2) { months_ += dx; moved = true; }
      }
      if (moved) { sound_->sound_cursor(); menu_dirty_ = true; }
      return nullptr;
    }

    /* ---- looking for the other yomogame ---- */

    uint32_t search_ms_{0};
    int search_dots_{-1};
    bool radio_failed_{false};

    void start_search(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Koikoi);
      radio_failed_ = !koikoi_link::begin(kMonthsOf[months_]);
      screen_area::use(s);
      s.fillScreen(t.screen);
      header_.draw(s, ui::Sys::Koikoi, "VS LINK");
      jt(s, "B やめる", SCREEN_W / 2, 231, t.dim, t.screen, MC_DATUM);
      if (radio_failed_) jt(s, "無線を始められませんでした", SCREEN_W / 2, 110, ui::rgb(0xe5484d), t.screen, MC_DATUM);
      search_ms_ = millis();
      search_dots_ = -1;
      prev_ = ctx.buttons.get();
      state_ = State::SEARCHING;
    }

    void tick_searching(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      const ui::Theme& t = ui::theme(ui::Sys::Koikoi);
      header_.tick(millis(), ctx.power.status());
      koikoi_link::poll();
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;
      if (pressed(b.B, p.B)) { sound_->sound_cancel(); enter_menu(ctx); return; }
      if (radio_failed_) return;
      auto ph = koikoi_link::phase();
      if (ph == koikoi_link::Phase::kPlaying) { start_link(ctx); return; }
      int dots = (millis() - search_ms_) / 400 % 4;
      if (dots != search_dots_) {
        search_dots_ = dots;
        char v[80];
        static const char* const kDots[4] = {"", "・", "・・", "・・・"};
        snprintf(v, sizeof(v), "あいてを探しています%s", kDots[dots]);
        // drawn off screen and pushed at once (no flicker)
        const char* sub = ph == koikoi_link::Phase::kStarting ? "見つかりました。はじめます" : "もう一台でも VS LINK を選んでください";
        TFT_eSprite* sp = make_sprite(s, SCREEN_W - 13, 40);
        if (sp) {
          sp->fillSprite(t.screen);
          jt(*sp, v, 30, 10, TFT_WHITE, t.screen, ML_DATUM);
          jt(*sp, sub, 30, 28, t.dim, t.screen, ML_DATUM);
          sp->pushSprite(0, 100);
          free_sprite(sp);
        } else {
          s.fillRect(0, 100, SCREEN_W - 13, 40, t.screen);
          jt(s, v, 30, 110, TFT_WHITE, t.screen, ML_DATUM);
          jt(s, sub, 30, 128, t.dim, t.screen, ML_DATUM);
        }
      }
    }

    /* ---- the game ---- */

    static constexpr int kW = SCREEN_W;        // the play area: the whole screen (no battery drawn)
    static constexpr int kHandW = 27, kHandH = 40, kHandPitch = 30, kHandY = 196;
    static constexpr int kFieldW = 27, kFieldH = 40, kFieldX = 34, kFieldY = 45, kFieldRowH = 44;
    static constexpr int kMiniW = 18, kMiniH = 27;
    static constexpr int kOppTakenY = 15, kMyTakenY = 143;
    static constexpr int kMsgY = 135, kMyLineY = 173;
    static constexpr int kDeckX = 2, kDeckY = kFieldY + (2 * kFieldRowH - 4 - kFieldH) / 2;
    // the taken cards' groups, by kind (brights, animals, ribbons side by
    // side; the plains, telling little, in one pile with their count)
    static constexpr int kGroupW[4] = {76, 84, 84, 37};   // the taken cards' groups, by kind
    static constexpr uint32_t kCpuMs = 950;       // the CPU's pause before each choice
    static constexpr uint32_t kRivalMs = 300;     // a rival's (over the link: they took their own time)
    static constexpr uint32_t kDrawMs = 250;      // before the deck's card is drawn
    // a move: the card to where it goes (onto the card it takes), a pause,
    // then the cards taken to their pile
    static constexpr uint32_t kMoveMs = 500, kHoldMs = 180, kTakeMs = 550;

    Game game_;
    bool link_{false};
    int end_sound_key_{-1};         // the result last sounded (month * 2 + game over)
    bool easy_{false};              // VS CPU, easy: good cards dealt to me, a CPU that gives way
    int me_{0};                     // the player at the bottom
    TFT_eSprite* canvas_{nullptr};
    bool dirty_{true};
    int hand_sel_{0};
    int pick_sel_{0};               // into the pending card's two matches
    int decide_sel_{0};             // 0 stop, 1 koikoi
    bool paused_{false};
    int pause_sel_{0};
    uint32_t act_at_{0};            // the next choice (the other player's, or a draw) no sooner than this
    char banner_[64]{};             // a moment's message in the middle line
    uint32_t banner_until_{0};
    bool desync_{false};
    bool counted_{false};           // the game's result recorded
    // a yaku just made: its name(s) shown big over the field (once the
    // cards are still), before the stop-or-koikoi choice
    const char* ann_[kYakuCount]; int ann_n_{0}, ann_pl_{0};
    bool ann_pending_{false};
    YakuList turn_yaku_{};          // the mover's yaku as its turn began
    uint32_t ann_until_{0};
    static constexpr uint32_t kAnnounceMs = 2300;
    // a month's start: "N月目" shown big before anything happens (a dealt
    // hand's end, or the first move)
    uint32_t intro_until_{0};
    static constexpr uint32_t kIntroMs = 1800;

    // Where each card is shown: w 0 not shown; back: face down.
    struct Spot { int16_t x, y, w, h; bool back; };
    struct Layout { Spot at[48]; };

    // the move being shown
    bool anim_{false};
    uint32_t anim_t0_{0};
    bool anim_two_{false};          // a take: the second stage
    bool anim_landed_{false};       // the mover is on the card it takes (its sound made)
    Layout from_, mid_, to_;
    bool moving_[48];
    Game anim_old_;                 // the game before the move: its counts and yaku shown until the cards land

    // the game the counts, yaku and points show: as before a move until it is over
    const Game& shown() const { return anim_ ? anim_old_ : game_; }


    void begin_play(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      if (!canvas_) canvas_ = make_sprite(s, kW, SCREEN_H);
      screen_area::use(s);
      s.fillScreen(colors::kBg);
      hand_sel_ = pick_sel_ = decide_sel_ = 0;
      paused_ = false;
      anim_ = false;
      ann_pending_ = false;
      ann_until_ = 0;
      end_sound_key_ = -1;
      other_choice_ = -1;
      other_pressed_ = false;
      banner_until_ = 0;
      desync_ = false;
      counted_ = false;
      intro_until_ = millis() + kIntroMs;
      act_at_ = intro_until_ + kCpuMs;
      dirty_ = true;
      prev_ = ctx.buttons.get();
      state_ = State::PLAYING;
    }

    void start_cpu(Context& ctx) {
      koikoi_link::end();
      link_ = false;
      me_ = 0;
      easy_ = level_ == 1;
      game_.favored = easy_ ? me_ : -1;   // the easy game: good cards dealt to me
      game_.start(esp_random() | 1, kMonthsOf[months_], first_ == 0 ? me_ : me_ ^ 1);
      begin_play(ctx);
    }

    void start_link(Context& ctx) {
      auto& l = koikoi_link::st();
      link_ = true;
      me_ = l.host ? 0 : 1;
      easy_ = false;
      game_.favored = -1;
      game_.start(l.seed, l.months, l.dealer);
      begin_play(ctx);
    }

    bool my_choice() const {
      auto ph = game_.phase;
      return game_.turn == me_ && (ph == Phase::kPlay || ph == Phase::kPlayPick || ph == Phase::kDrawPick || ph == Phase::kDecide);
    }

    bool can_take(int c) const {
      uint8_t m[4];
      return game_.matches(c, m) > 0;
    }

    /* ---- where the cards are ---- */

    void field_rect(int i, int n, int& x, int& y) const {
      // always two rows, filled top and bottom by turns (a new card leaves
      // the others where they are); closer together past 7 a row
      int cols = max(1, (n + 1) / 2);
      int pitch = min(kFieldW + 3, (kW - kFieldX - kFieldW) / max(1, cols - 1));
      x = kFieldX + (i / 2) * pitch;
      y = kFieldY + (i % 2) * kFieldRowH;
    }

    int hand_x0(int n) const { return (kW - (n * kHandPitch - (kHandPitch - kHandW))) / 2; }

    // The cards' places in game g (sel: my chosen hand card, raised; -1 none).
    void layout(const Game& g, int sel, Layout& l) const {
      memset(&l, 0, sizeof(l));
      int op = me_ ^ 1;
      int n = g.hand_n[me_], x0 = hand_x0(n);
      for (int i = 0; i < n; i++) l.at[g.hand[me_][i]] = {(int16_t)(x0 + i * kHandPitch), (int16_t)(kHandY - (i == sel ? 3 : 0)), kHandW, kHandH, false};
      // the other player's hand: small backs over the deck
      for (int i = 0; i < g.hand_n[op]; i++) l.at[g.hand[op][i]] = {(int16_t)(2 + i * 3), (int16_t)(kFieldY + 2), 8, 12, true};
      for (int i = 0; i < g.field_n; i++) {
        int x, y;
        field_rect(i, g.field_n, x, y);
        l.at[g.field[i]] = {(int16_t)x, (int16_t)y, kFieldW, kFieldH, false};
      }
      if (g.deck_n) l.at[g.deck[g.deck_n - 1]] = {kDeckX, kDeckY, kFieldW, kFieldH, true};
      if (g.phase == Phase::kPlayPick || g.phase == Phase::kDrawPick)
        // in play, choosing: at the field's right end, between its rows
        l.at[g.pending] = {(int16_t)(kW - kFieldW - 4), (int16_t)(kFieldY + (2 * kFieldRowH - 4 - kFieldH) / 2), kFieldW, kFieldH, false};
      for (int pl = 0; pl < 2; pl++) {
        int y = pl == me_ ? kMyTakenY : kOppTakenY, x = 1;
        for (int k = 0; k < 4; k++) {
          uint8_t cs[48]; int c = 0;
          for (int i = 0; i < g.taken_n[pl]; i++) if (info(g.taken[pl][i]).kind == k) cs[c++] = g.taken[pl][i];
          int pitch = k == 3 ? 0 : c > 1 ? min(kMiniW + 1, (kGroupW[k] - 2 - kMiniW) / (c - 1)) : 0;
          for (int i = 0; i < c; i++) l.at[cs[i]] = {(int16_t)(x + i * pitch), (int16_t)y, kMiniW, kMiniH, false};
          x += kGroupW[k];
        }
      }
    }

    int shown_sel() const { return my_choice() && game_.phase == Phase::kPlay ? hand_sel_ : -1; }

    /* ---- choices ---- */

    // An action by the player whose turn it is, shown as cards moving;
    // over the link, our choices go to the other side (a draw is done by
    // each side on its own).
    void act(int a) {
      int p = game_.turn;
      Phase before = game_.phase;
      uint32_t h = game_.hash();
      Game old = game_;
      anim_old_ = old;
      // the yaku as the turn began (a yaku made by the card played is only
      // decided on after the draw, so compare with the turn's start)
      if (before == Phase::kPlay) turn_yaku_ = old.yaku(p);
      YakuList yb = turn_yaku_;
      layout(old, shown_sel(), from_);
      // the card that moves: the one played, chosen for, or drawn
      int mover = before == Phase::kPlay ? a : before == Phase::kDraw ? old.deck[old.deck_n - 1] : old.pending;
      if (!game_.apply(a)) return;
      if (link_ && p == me_ && before != Phase::kDraw) koikoi_link::push((uint8_t)a, h);
      hand_sel_ = min(hand_sel_, max(0, game_.hand_n[me_] - 1));
      pick_sel_ = 0;
      decide_sel_ = 0;
      layout(game_, -1, to_);
      bool made = game_.phase == Phase::kDecide || (game_.phase == Phase::kMonthEnd && game_.end_how == EndHow::kStop);
      if (before != Phase::kDecide && made) {
        YakuList ya = game_.yaku(p);
        ann_n_ = 0;
        for (int k = 0; k < kYakuCount; k++) if (ya.pts[k] > yb.pts[k]) ann_[ann_n_++] = yaku_jp(k);
        ann_pl_ = p;
        ann_pending_ = ann_n_ > 0;
      }
      if (before == Phase::kDecide) {
        if (a == 1) {
          snprintf(banner_, sizeof(banner_), "%s：こいこい！", name_of(p));
          banner_until_ = millis() + 1800;
          sound_->sound_koikoi();
        }
      } else {
        start_anim(old, p, mover);
        // all three of the month's on the field taken at once: say so (no choice there)
        if (game_.taken_n[p] - old.taken_n[p] == 4) {
          snprintf(banner_, sizeof(banner_), "同じ月の3枚をまとめて取りました");
          banner_until_ = millis() + 2200;
        }
      }
      act_at_ = millis() + pause_ms();
      dirty_ = true;
    }

    // before the next step: a draw, or the other player's choice
    uint32_t pause_ms() const {
      if (game_.phase == Phase::kDraw) return kDrawMs;
      // the other's pick between two: its cursor shows as the card lands
      if (!my_choice() && (game_.phase == Phase::kPlayPick || game_.phase == Phase::kDrawPick)) return 0;
      return link_ ? kRivalMs : kCpuMs;
    }

    // from_ to to_: the mover first, onto the card it takes (or to its place);
    // then what was taken to the pile.
    void start_anim(const Game& old, int p, int mover) {
      memset(moving_, 0, sizeof(moving_));
      int took = game_.taken_n[p] - old.taken_n[p];
      anim_two_ = took > 0;
      mid_ = to_;
      if (anim_two_) {
        // stage one: everything as before but the mover, which goes onto
        // the first field card it takes (a little down and right of it)
        mid_ = from_;
        int onto = -1;
        for (int i = old.taken_n[p]; i < game_.taken_n[p]; i++) {
          int c = game_.taken[p][i];
          if (c != mover && onto < 0) onto = c;
          moving_[c] = true;
        }
        if (onto >= 0) {
          Spot s = from_.at[onto];
          mid_.at[mover] = {(int16_t)(s.x + 4), (int16_t)(s.y + 4), s.w, s.h, false};
        }
      }
      moving_[mover] = true;
      anim_mover_ = mover;
      if (from_.at[mover].w == 0) from_.at[mover] = mid_.at[mover];
      // a card not shown before (the deck's new top card) is where it ends up from the start
      for (int c = 0; c < 48; c++) {
        if (from_.at[c].w == 0) from_.at[c] = to_.at[c];
        if (mid_.at[c].w == 0) mid_.at[c] = to_.at[c];
      }
      
      anim_ = true;
      anim_landed_ = false;
      anim_t0_ = millis();
    }

    static int ease(int a, int b, int t) {   // t 0..256, slowing at the end
      int e = 256 - (256 - t) * (256 - t) / 256;
      return a + (b - a) * e / 256;
    }

    static Spot lerp(const Spot& a, const Spot& b, int t) {
      return {(int16_t)ease(a.x, b.x, t), (int16_t)ease(a.y, b.y, t), (int16_t)ease(a.w, b.w, t), (int16_t)ease(a.h, b.h, t),
              t < 128 ? a.back && b.back : b.back};
    }

    // Where the cards are now (the move under way or not); false: no move.
    bool anim_frame(Layout& now_l, uint32_t now) {
      if (!anim_) return false;
      uint32_t t = now - anim_t0_;
      uint32_t total = kMoveMs + (anim_two_ ? kHoldMs + kTakeMs : 0);
      if (t >= total) {
        anim_ = false;
        if (anim_two_) 
        return false;
      }
      if (anim_two_ && !anim_landed_ && t >= kMoveMs) {   // onto the card it takes: a clack
        anim_landed_ = true;
        sound_->sound_hold();
      }
      for (int c = 0; c < 48; c++) {
        if (t < kMoveMs) {
          int k = (int)(t * 256 / kMoveMs);
          now_l.at[c] = c == anim_mover() ? lerp(from_.at[c], mid_.at[c], k) : (anim_two_ ? from_.at[c] : lerp(from_.at[c], to_.at[c], k));
        } else if (t < kMoveMs + kHoldMs) {
          now_l.at[c] = mid_.at[c];
        } else {
          int k = (int)((t - kMoveMs - kHoldMs) * 256 / kTakeMs);
          now_l.at[c] = lerp(mid_.at[c], to_.at[c], k);
        }
        if (now_l.at[c].w == 0 && to_.at[c].w) now_l.at[c] = to_.at[c];
      }
      return true;
    }

    int anim_mover_{-1};
    int anim_mover() const { return anim_mover_; }

    void tick_playing(Context& ctx) {
      TFT_eSPI& s = ctx.screen;
      uint32_t now = millis();
      input::ButtonState b = ctx.buttons.get();
      input::ButtonState p = prev_;
      prev_ = b;

      if (link_) {
        koikoi_link::poll();
        auto ph = koikoi_link::phase();
        bool gone = ph == koikoi_link::Phase::kLost || ph == koikoi_link::Phase::kLeft;
        if (gone && game_.phase != Phase::kGameEnd) {
          anim_ = false;
          draw(s);   // with the message box
          if (pressed(b.A, p.A) || pressed(b.B, p.B)) { enter_menu(ctx); }
          return;
        }
      }
      if (banner_until_ && (int32_t)(now - banner_until_) >= 0) { banner_until_ = 0; dirty_ = true; }
      if (anim_) {
        draw(s);
        if (!anim_) { act_at_ = millis() + pause_ms(); dirty_ = true; }
        return;
      }
      if (ann_pending_) {   // the cards are still: the yaku, big
        ann_pending_ = false;
        ann_until_ = now + kAnnounceMs;
        sound_->sound_yaku();
        draw(s);
        return;
      }
      if (intro_until_) {   // the month's title: A skips it
        if ((int32_t)(now - intro_until_) < 0 && !pressed(b.A, p.A)) {
          if (dirty_) draw(s);
          return;
        }
        intro_until_ = 0;
        act_at_ = now + kCpuMs;
        dirty_ = true;
        draw(s);
        return;
      }
      if (ann_until_) {
        if ((int32_t)(now - ann_until_) < 0) return;
        ann_until_ = 0;
        act_at_ = now + pause_ms();
        dirty_ = true;
      }

      // a month's or the game's result shown: won or lost, as in TETRIS
      bool ended = game_.phase == Phase::kMonthEnd || game_.phase == Phase::kGameEnd;
      int key = game_.month * 2 + (game_.phase == Phase::kGameEnd);
      if (ended && key != end_sound_key_) {
        end_sound_key_ = key;
        int w = game_.phase == Phase::kMonthEnd ? game_.end_winner
              : game_.total[me_] > game_.total[me_ ^ 1] ? me_ : game_.total[me_] < game_.total[me_ ^ 1] ? (me_ ^ 1) : -1;
        if (w == me_) sound_->sound_success();
        else if (w >= 0) sound_->sound_fail();
      }

      if (paused_) { tick_pause(ctx, b, p); if (dirty_) draw(s); return; }
      if (pressed(b.START, p.START)) { paused_ = true; pause_sel_ = 0; dirty_ = true; draw(s); return; }

      switch (game_.phase) {
        case Phase::kMonthEnd:
          if (pressed(b.A, p.A)) {
            game_.next_month();
            hand_sel_ = 0;
            if (game_.phase != Phase::kGameEnd) intro_until_ = now + kIntroMs;
            act_at_ = now + kCpuMs;
            dirty_ = true;
          }
          break;
        case Phase::kGameEnd:
          if (!counted_) {
            counted_ = true;
            if (!link_) {
              int d = game_.total[me_] - game_.total[me_ ^ 1];
              Records::get().add(easy_ ? 1 : 0, d > 0 ? 0 : d < 0 ? 1 : 2);
            }
          }
          if (pressed(b.A, p.A) || pressed(b.B, p.B)) { enter_menu(ctx); return; }
          break;
        case Phase::kDraw:   // either player's: no choice, on both sides
          if ((int32_t)(now - act_at_) >= 0) act(0);
          break;
        default:
          if (my_choice()) tick_mine(b, p);
          else tick_other(now);
          break;
      }
      if (link_) koikoi_link::cursor(game_.hash(), anim_ ? -1 : my_cursor());
      if (dirty_) draw(s);
    }

    // the other player: the CPU after a pause, or the link's next move. A
    // choice between two (which card to take, stop or koikoi) is acted out:
    // its cursor shows, moves between the two, and lands on its choice,
    // which is pressed (lit a moment) before it is made.
    int other_choice_{-1};          // the action being acted out (-1: none)
    int other_seq_[3]{}, other_seq_n_{0}, other_step_{0};
    int other_sel_{0};              // where its cursor is now
    bool other_pressed_{false};
    uint32_t other_at_{0};          // its next step
    static constexpr uint32_t kCursorMs = 450, kPressMs = 400;

    // My cursor while I choose between two (-1: not choosing), for the link.
    int my_cursor() const {
      if (!my_choice()) return -1;
      if (game_.phase == Phase::kPlayPick || game_.phase == Phase::kDrawPick) return pick_sel_;
      if (game_.phase == Phase::kDecide) return decide_sel_;
      return -1;
    }

    // The other player's cursor while it chooses between two, or -1: acted
    // out (the CPU's, or a choice come over the link), or the link's live one.
    int peer_cur_{-1};
    int other_cursor() const {
      if (my_choice()) return -1;
      if (other_choice_ >= 0) return other_sel_;
      if (link_ && !anim_ && (game_.phase == Phase::kPlayPick || game_.phase == Phase::kDrawPick || game_.phase == Phase::kDecide))
        return koikoi_link::peer_cursor(game_.hash());
      return -1;
    }

    void tick_other(uint32_t now) {
      if (link_ && other_choice_ < 0) {   // its cursor moved: drawn again
        int c = other_cursor();
        if (c != peer_cur_) { peer_cur_ = c; dirty_ = true; }
      }
      if (other_choice_ >= 0) {
        if ((int32_t)(now - other_at_) < 0) return;
        if (other_pressed_) {
          int a = other_choice_;
          other_choice_ = -1;
          other_pressed_ = false;
          act(a);
          return;
        }
        if (other_step_ + 1 < other_seq_n_) {
          other_sel_ = other_seq_[++other_step_];
          
          other_at_ = now + kCursorMs;
        } else {
          other_pressed_ = true;
          
          other_at_ = now + kPressMs;
        }
        dirty_ = true;
        return;
      }
      if ((int32_t)(now - act_at_) < 0) return;
      int a;
      if (!link_) {
        a = easy_ ? cpu::choose_easy(game_) : cpu::choose(game_);
      } else {
        koikoi_link::Move m;
        if (!koikoi_link::pop(m)) return;
        if (m.hash != game_.hash() && !desync_) {
          desync_ = true;
          Serial.printf("[koikoi] desync: ours %08x, theirs %08x\n", (unsigned)game_.hash(), (unsigned)m.hash);
        }
        a = m.action;
      }
      int target = -1;
      if (game_.phase == Phase::kDecide) {
        target = a ? 1 : 0;
      } else if (game_.phase == Phase::kPlayPick || game_.phase == Phase::kDrawPick) {
        uint8_t m[4];
        int mk = game_.matches(game_.pending, m);
        for (int k = 0; k < mk; k++) if (m[k] == a) target = k;
      }
      if (target < 0) { act(a); return; }
      if (link_) {   // its cursor was shown live: its choice, pressed
        other_seq_n_ = 1;
        other_seq_[0] = target;
        other_step_ = 0;
        other_sel_ = target;
        other_pressed_ = true;
        other_choice_ = a;
        other_at_ = now + kPressMs;
        dirty_ = true;
        return;
      }
      // the cursor starts on the first; it looks at the other before
      // settling on the first, or goes straight to the second
      other_seq_n_ = 0;
      other_seq_[other_seq_n_++] = 0;
      other_seq_[other_seq_n_++] = 1;
      if (target == 0) other_seq_[other_seq_n_++] = 0;
      other_step_ = 0;
      other_sel_ = 0;
      other_pressed_ = false;
      other_choice_ = a;
      other_at_ = now + kCursorMs * 2 / 3;
      
      dirty_ = true;
    }

    void tick_mine(const input::ButtonState& b, const input::ButtonState& p) {
      int dx = pressed(b.RIGHT, p.RIGHT) - pressed(b.LEFT, p.LEFT);
      int dy = pressed(b.DOWN, p.DOWN) - pressed(b.UP, p.UP);
      switch (game_.phase) {
        case Phase::kPlay: {
          int n = game_.hand_n[me_];
          if (dx) { hand_sel_ = (hand_sel_ + dx + n) % n; dirty_ = true; }
          if (pressed(b.A, p.A)) act(game_.hand[me_][hand_sel_]);
          break;
        }
        case Phase::kPlayPick:
        case Phase::kDrawPick: {
          if (dx) { pick_sel_ ^= 1; dirty_ = true; }
          if (pressed(b.A, p.A)) {
            uint8_t m[4];
            game_.matches(game_.pending, m);
            act(m[pick_sel_]);
          }
          break;
        }
        case Phase::kDecide:
          if (dy || dx) { decide_sel_ ^= 1; dirty_ = true; }
          if (pressed(b.A, p.A)) act(decide_sel_);
          break;
        default: break;
      }
    }

    void tick_pause(Context& ctx, const input::ButtonState& b, const input::ButtonState& p) {
      int d = pressed(b.DOWN, p.DOWN) - pressed(b.UP, p.UP);
      if (d) { pause_sel_ ^= 1; dirty_ = true; }
      bool resume = pressed(b.B, p.B) || pressed(b.START, p.START) || (pressed(b.A, p.A) && pause_sel_ == 0);
      if (resume) { paused_ = false; dirty_ = true; return; }
      if (pressed(b.A, p.A) && pause_sel_ == 1) { enter_menu(ctx); }
    }

    /* ---- drawing (the play screen's words in Japanese: jp_text.h) ---- */

    // s in PixelMplus 12 at scale, placed by datum (its 12 rows x scale tall),
    // on bg.
    static int jw(const char* s, int scale = 1) { return jp_text::width(s) * scale; }
    static void jt(TFT_eSPI& g, const char* s, int x, int y, uint16_t fg, uint16_t bg, uint8_t datum = TL_DATUM, int scale = 1) {
      int w = jw(s, scale), h = 12 * scale;
      int hz = datum % 3, vt = datum / 3;
      int x0 = x - (hz == 1 ? w / 2 : hz == 2 ? w : 0), y0 = y - (vt == 1 ? h / 2 : vt == 2 ? h : 0);
      g.fillRect(x0, y0, w, h, bg);
      jp_text::draw(g, s, x0, y0, fg, scale);
    }

    static const char* yaku_jp(int y) {
      static const char* const n[kYakuCount] = {"五光", "四光", "雨四光", "三光", "猪鹿蝶", "赤短", "青短", "花見で一杯",
                                                "月見で一杯", "タネ", "タン", "カス"};
      return n[y];
    }

    const char* name_of(int pl) const { return pl == me_ ? "あなた" : link_ ? "あいて" : "CPU"; }

    static void outline(TFT_eSprite& g, int x, int y, int w, int h, uint16_t col, int t = 2) {
      for (int k = 1; k <= t; k++) g.drawRect(x - k, y - k, w + 2 * k, h + 2 * k, col);
    }

    static void card_at(TFT_eSprite& g, int c, const Spot& s) {
      if (s.w <= 0) return;
      if (s.back) cards::back(g, s.x, s.y, s.w, s.h);
      else cards::draw(g, c, s.x, s.y, s.w, s.h);
    }

    // The yaku a player has made (yellow), and those near (grey): two of
    // the three of a set (one of hanami's or tsukimi's two, or the cup),
    // two brights, 3 animals or ribbons, 7 plains; none the other player
    // has made impossible by taking a card it needs.
    struct Chip { char name[24]; bool made; };
    int chips(int pl, Chip* out, int max_n) const {
      int n = 0;
      bool mine[48] = {}, theirs[48] = {};
      for (int i = 0; i < shown().taken_n[pl]; i++) mine[shown().taken[pl][i]] = true;
      for (int i = 0; i < shown().taken_n[pl ^ 1]; i++) theirs[shown().taken[pl ^ 1][i]] = true;
      YakuList y = shown().yaku(pl);
      int brights = 0, brights_left = 0, animals = 0, ribbons = 0, plains = 0;
      for (int c = 0; c < 48; c++) {
        Kind k = info(c).kind;
        if (k == kBright) { brights += mine[c]; brights_left += !theirs[c]; }
        if (mine[c]) { animals += k == kAnimal; ribbons += k == kRibbon; plains += k == kPlain; }
      }
      // a chip: the yaku's name, with a count where it says how far along
      auto add = [&](int yk, int count, bool made) {
        if (n >= max_n) return;
        if (count > 0) snprintf(out[n].name, sizeof(out[n].name), "%s%d", yaku_jp(yk), count);
        else snprintf(out[n].name, sizeof(out[n].name), "%s", yaku_jp(yk));
        out[n++].made = made;
      };
      for (int k = 0; k < kYakuCount; k++)
        if (y.pts[k]) add(k, k == kTane ? animals : k == kTan ? ribbons : k == kKasu ? plains : 0, true);
      auto set_near = [&](int yk, const int* cs, int cn, int need) {
        if (y.pts[yk]) return;
        int have = 0;
        for (int i = 0; i < cn; i++) { if (theirs[cs[i]]) return; have += mine[cs[i]]; }
        if (have >= need) add(yk, have, false);
      };
      bool bright_made = y.pts[kGoko] || y.pts[kShiko] || y.pts[kAmeShiko] || y.pts[kSanko];
      if (!bright_made && brights >= 2 && brights_left >= 3) add(kSanko, brights, false);
      static const int kIno[3] = {kBoar, kDeer, kButterfly}, kAka[3] = {1, 5, 9}, kAo[3] = {21, 33, 37};
      static const int kHana[2] = {kCurtain, kCup}, kTsuki[2] = {kMoon, kCup};
      set_near(kInoshikacho, kIno, 3, 2);
      set_near(kAkatan, kAka, 3, 2);
      set_near(kAotan, kAo, 3, 2);
      set_near(kHanami, kHana, 2, 1);
      set_near(kTsukimi, kTsuki, 2, 1);
      if (!y.pts[kTane] && animals >= 3) add(kTane, animals, false);
      if (!y.pts[kTan] && ribbons >= 3) add(kTan, ribbons, false);
      if (!y.pts[kKasu] && plains >= 7) add(kKasu, plains, false);
      return n;
    }

    // "あなた 親 12点" then koikoi (if called) and the yaku chips, up to right
    void draw_line(TFT_eSprite& g, int pl, int y, int right) {
      char v[24];
      jt(g, name_of(pl), 2, y, pl == me_ ? colors::kTitle : colors::kLabel, colors::kBg);
      int x = 2 + jw(name_of(pl)) + 2;
      if (shown().dealer == pl) { jt(g, "親", x, y, colors::kAccent, colors::kBg); x += 12; }
      snprintf(v, sizeof(v), "%d点", shown().total[pl]);
      jt(g, v, max(x + 4, 56), y, TFT_WHITE, colors::kBg);
      x = max(x + 4, 56) + jw(v) + 6;
      auto chip = [&](const char* t, uint16_t fg, uint16_t bg) {
        int w = jw(t) + 4;
        if (x + w > right) return;
        g.fillRect(x, y - 1, w, 14, bg);
        jt(g, t, x + 2, y, fg, bg);
        x += w + 3;
      };
      if (shown().koi[pl]) {
        snprintf(v, sizeof(v), shown().koi[pl] > 1 ? "こいこい%d" : "こいこい", shown().koi[pl]);
        chip(v, colors::kTitle, colors::kAccent);
      }
      Chip cs[12];
      int n = chips(pl, cs, 12);
      for (int i = 0; i < n; i++)
        chip(cs[i].name, cs[i].made ? colors::kModal : ui::rgb(0x9aa596), cs[i].made ? colors::kSelect : ui::rgb(0x2c3a28));
    }

    void draw(TFT_eSPI& s) {
      dirty_ = false;
      if (!canvas_) return;
      TFT_eSprite& g = *canvas_;
      uint32_t now = millis();
      Layout l;
      bool moving = anim_frame(l, now);
      if (!moving) layout(game_, shown_sel(), l);
      g.fillSprite(colors::kBg);

      int op = me_ ^ 1;
      draw_line(g, op, 1, kW - 48);
      char v[40];
      snprintf(v, sizeof(v), "%d/%d月", min(game_.month + 1, game_.months), game_.months);
      jt(g, v, kW - 2, 1, colors::kLabel, colors::kBg, TR_DATUM);
      for (int pl = 0; pl < 2; pl++) {   // the taken groups' ground
        int x = 1, y = pl == me_ ? kMyTakenY : kOppTakenY;
        int count[4] = {};
        for (int i = 0; i < shown().taken_n[pl]; i++) count[info(shown().taken[pl][i]).kind]++;
        for (int k = 0; k < 4; k++) {
          g.fillRect(x, y, kGroupW[k] - 2, kMiniH, colors::kFelt);
          if (k == 3) {
            snprintf(v, sizeof(v), "%d", count[k]);
            jt(g, v, x + kGroupW[k] - 3, y + kMiniH / 2, count[k] ? TFT_WHITE : ui::rgb(0x55684d), colors::kFelt, MR_DATUM);
          }
          x += kGroupW[k];
        }
      }
      if (game_.deck_n > 1 || (game_.deck_n == 1 && moving)) cards::back(g, kDeckX, kDeckY, kFieldW, kFieldH);
      draw_line(g, me_, kMyLineY, kW - 1);

      // the cards: those still first, the moving ones over them, and the
      // card played or drawn over all (onto the card it takes)
      for (int pass = 0; pass < 2; pass++)
        for (int c = 0; c < 48; c++)
          if ((moving && moving_[c]) == (pass == 1) && !(moving && c == anim_mover_)) card_at(g, c, l.at[c]);
      if (moving && anim_mover_ >= 0) card_at(g, anim_mover_, l.at[anim_mover_]);

      bool choosing = game_.phase == Phase::kPlayPick || game_.phase == Phase::kDrawPick;
      if (!moving) {
        // my hand: the cards that can take a field card in yellow, the
        // chosen one raised in white; the field cards it would take in blue
        // (nothing to take: the empty place it would go to); while choosing
        // between two, the one under the cursor in yellow
        bool playing = my_choice() && game_.phase == Phase::kPlay;
        if (playing) {
          for (int i = 0; i < game_.hand_n[me_]; i++) {
            int c = game_.hand[me_][i];
            const Spot& sp = l.at[c];
            if (can_take(c)) outline(g, sp.x, sp.y, sp.w, sp.h, colors::kSelect, i == hand_sel_ ? 2 : 1);
            if (i == hand_sel_) outline(g, sp.x, sp.y, sp.w, sp.h, TFT_WHITE, can_take(c) ? 0 : 2);
            if (i == hand_sel_ && can_take(c)) g.drawRect(sp.x - 3, sp.y - 3, sp.w + 6, sp.h + 6, TFT_WHITE);
          }
          int sm = month_of(game_.hand[me_][hand_sel_]);
          for (int i = 0; i < game_.field_n; i++)
            if (month_of(game_.field[i]) == sm) { const Spot& sp = l.at[game_.field[i]]; outline(g, sp.x, sp.y, sp.w, sp.h, colors::kMatch, 1); }
          if (!can_take(game_.hand[me_][hand_sel_])) {
            int x, y;
            field_rect(game_.field_n, game_.field_n + 1, x, y);
            g.fillRect(x, y, kFieldW, kFieldH, colors::kFelt);
            outline(g, x + 2, y + 2, kFieldW - 4, kFieldH - 4, colors::kMatch, 2);
          }
        }
        if (choosing) {
          const Spot& ps = l.at[game_.pending];
          outline(g, ps.x, ps.y, ps.w, ps.h, colors::kSelect);
          int osel = other_cursor();
          bool acting = osel >= 0;
          if (my_choice() || acting) {
            int sel = acting ? osel : pick_sel_;
            uint8_t m[4];
            int mk = game_.matches(game_.pending, m);
            for (int k = 0; k < mk; k++) {
              const Spot& sp = l.at[m[k]];
              outline(g, sp.x, sp.y, sp.w, sp.h, k == sel ? colors::kSelect : colors::kMatch, 2);
              if (k == sel) {
                g.drawRect(sp.x - 3, sp.y - 3, sp.w + 6, sp.h + 6, TFT_WHITE);
                if (acting && other_pressed_) {   // pressed: a thick white frame
                  g.drawRect(sp.x - 4, sp.y - 4, sp.w + 8, sp.h + 8, TFT_WHITE);
                  g.drawRect(sp.x - 5, sp.y - 5, sp.w + 10, sp.h + 10, TFT_WHITE);
                }
              }
            }
          }
        }
      }

      // the middle line: whose turn (once the cards are still), or a
      // moment's message
      const char* msg = nullptr;
      char mb[40];
      if (banner_until_) msg = banner_;
      else if (intro_until_ || moving || game_.phase == Phase::kMonthEnd || game_.phase == Phase::kGameEnd || game_.phase == Phase::kDraw) msg = nullptr;
      else if (my_choice()) msg = choosing ? "取る札を ←→ で選んで A" : game_.phase == Phase::kDecide ? "役ができました！" : "あなたの番です";
      else { snprintf(mb, sizeof(mb), "%sの番です", name_of(op)); msg = mb; }
      if (desync_) msg = "あいてと状態がずれました";
      if (msg) jt(g, msg, kW / 2, kMsgY, banner_until_ ? colors::kAccent : colors::kTitle, colors::kBg, MC_DATUM);


      if (intro_until_) draw_intro(g);
      else if (ann_until_) draw_announce(g);
      else if (!moving) {
        if (game_.phase == Phase::kDecide) draw_decide(g);
        if (game_.phase == Phase::kMonthEnd) draw_month_end(g);
        if (game_.phase == Phase::kGameEnd) draw_game_end(g);
      }
      if (link_) {
        auto ph = koikoi_link::phase();
        if ((ph == koikoi_link::Phase::kLost || ph == koikoi_link::Phase::kLeft) && game_.phase != Phase::kGameEnd)
          draw_box(g, ph == koikoi_link::Phase::kLeft ? "あいてが抜けました" : "通信が切れました", nullptr, 0, "A メニューへ");
      }
      if (paused_) draw_pause(g);
      g.pushSprite(0, 0);
    }

    // The yaku just made, big across the middle of the screen: whose (or
    // "役ができました！" for mine), the names, the points they make now.
    void draw_announce(TFT_eSprite& g) {
      int lines = ann_n_ > 2 ? 2 : ann_n_;
      int sc = 4;
      char row[2][128] = {};
      for (int i = 0; i < ann_n_; i++) {   // up to two rows, joined by "・"
        char* r = row[lines == 2 ? i % 2 : 0];
        if (*r) strcat(r, "・");
        strcat(r, ann_[i]);
      }
      for (int i = 0; i < lines; i++) while (sc > 1 && jw(row[i], sc) > kW - 20) sc--;
      if (lines == 2 && sc > 3) sc = 3;
      char who[40], pts[24];
      if (ann_pl_ == me_) snprintf(who, sizeof(who), "役ができました！");
      else snprintf(who, sizeof(who), "%sの役ができました", name_of(ann_pl_));
      snprintf(pts, sizeof(pts), "%d点", game_.yaku(ann_pl_).total());
      int names_h = lines * 12 * sc + (lines - 1) * 6;
      int h = 10 + 24 + 8 + names_h + 8 + 12 + 10;
      int y = (SCREEN_H - h) / 2 - 6;
      g.fillRect(0, y, kW, h, colors::kModal);
      for (int k = 0; k < 2; k++) {
        g.drawFastHLine(0, y + k * 3, kW, colors::kSelect);
        g.drawFastHLine(0, y + h - 1 - k * 3, kW, colors::kSelect);
      }
      int cy = y + 10;
      jt(g, who, kW / 2, cy, ann_pl_ == me_ ? colors::kAccent : colors::kLabel, colors::kModal, TC_DATUM, 2);
      cy += 24 + 8;
      for (int i = 0; i < lines; i++)
        jt(g, row[i], kW / 2, cy + i * (12 * sc + 6), colors::kSelect, colors::kModal, TC_DATUM, sc);
      cy += names_h + 8;
      jt(g, pts, kW / 2, cy, TFT_WHITE, colors::kModal, TC_DATUM);
    }

    // The month starting, big across the middle: "N月目", of how many,
    // and who plays first.
    void draw_intro(TFT_eSprite& g) {
      char t[24], sub[48];
      bool last = game_.month + 1 >= game_.months;
      snprintf(t, sizeof(t), "%d月目", game_.month + 1);
      if (last && game_.months > 1) snprintf(sub, sizeof(sub), "最後の月です（全%d月）", game_.months);
      else snprintf(sub, sizeof(sub), "全%d月", game_.months);
      char first[40];
      if (game_.dealer == me_) snprintf(first, sizeof(first), "あなたが先に打ちます");
      else snprintf(first, sizeof(first), "%sが先に打ちます", name_of(game_.dealer));
      int h = 10 + 48 + 8 + 12 + 6 + 12 + 10;
      int y = (SCREEN_H - h) / 2 - 6;
      g.fillRect(0, y, kW, h, colors::kModal);
      for (int k = 0; k < 2; k++) {
        g.drawFastHLine(0, y + k * 3, kW, colors::kSelect);
        g.drawFastHLine(0, y + h - 1 - k * 3, kW, colors::kSelect);
      }
      int cy = y + 10;
      jt(g, t, kW / 2, cy, colors::kSelect, colors::kModal, TC_DATUM, 4);
      cy += 48 + 8;
      jt(g, sub, kW / 2, cy, colors::kLabel, colors::kModal, TC_DATUM);
      cy += 12 + 6;
      jt(g, first, kW / 2, cy, TFT_WHITE, colors::kModal, TC_DATUM);
    }

    // A box in the middle: a title (doubled if it fits), lines (label,
    // value), the keys. extra: room under the lines (its top: *below).
    void draw_box(TFT_eSprite& g, const char* title, const char* (*lines)[2], int n, const char* keys,
                  uint16_t title_col = colors::kTitle, int extra = 0, int* below = nullptr) {
      int w = 220, h = 46 + n * 15 + 18 + extra;
      int x = (kW - w) / 2, y = (SCREEN_H - h) / 2 - 6;
      if (below) *below = y + 36 + n * 15;
      g.fillRect(x, y, w, h, colors::kModal);
      g.drawRect(x, y, w, h, colors::kAccent);
      int sc = jw(title, 2) <= w - 16 ? 2 : 1;
      jt(g, title, x + w / 2, y + 18, title_col, colors::kModal, MC_DATUM, sc);
      for (int i = 0; i < n; i++) {
        jt(g, lines[i][0], x + 14, y + 36 + i * 15, colors::kLabel, colors::kModal);
        jt(g, lines[i][1], x + w - 14, y + 36 + i * 15, TFT_WHITE, colors::kModal, TR_DATUM);
      }
      if (keys) jt(g, keys, x + w / 2, y + h - 11, colors::kAccent, colors::kModal, MC_DATUM);
    }

    // The yaku made (name, points) into lines; their count.
    static int yaku_lines(const YakuList& y, char (*buf)[12], const char* (*lines)[2], int max_n) {
      int n = 0;
      for (int k = 0; k < kYakuCount && n < max_n; k++)
        if (y.pts[k]) {
          snprintf(buf[n], 12, "%d点", y.pts[k]);
          lines[n][0] = yaku_jp(k);
          lines[n][1] = buf[n];
          n++;
        }
      return n;
    }

    // The stop-or-koikoi box: mine to choose, or the other player's
    // (thinking, then its choice lit).
    void draw_decide(TFT_eSprite& g) {
      int pl = game_.turn;
      bool mine = pl == me_;
      YakuList y = game_.yaku(pl);
      char buf[12][12];
      const char* lines[12][2];
      int n = yaku_lines(y, buf, lines, 7);
      int pts = y.total();
      if (pts >= 7) pts *= 2;
      if (game_.koi[pl ^ 1]) pts *= 2;
      char stop[24], title[40];
      snprintf(stop, sizeof(stop), "%d点", pts);
      lines[n][0] = "いまあがると"; lines[n][1] = stop; n++;
      if (mine) snprintf(title, sizeof(title), "こいこいしますか？");
      else if (!other_pressed_) snprintf(title, sizeof(title), "%sが考えています…", name_of(pl));
      else snprintf(title, sizeof(title), other_choice_ ? "%s：こいこい！" : "%s：あがり！", name_of(pl));
      int w = 220, x = (kW - w) / 2, below = 0;
      draw_box(g, title, lines, n, nullptr, colors::kTitle, 10, &below);
      static const char* const kOpt[2] = {"あがる", "こいこい"};
      int sel = mine ? decide_sel_ : other_cursor();
      for (int i = 0; i < 2; i++) {
        int cx = x + w / 4 + i * w / 2, cy = below + 12;
        bool on = i == sel;
        bool down = on && !mine && other_pressed_;   // pressed: lit white
        uint16_t bg = down ? (uint16_t)TFT_WHITE : on ? colors::kAccent : colors::kModal;
        g.fillRect(cx - 44, cy - 10, 88, 20, bg);
        g.drawRect(cx - 44, cy - 10, 88, 20, colors::kAccent);
        jt(g, kOpt[i], cx, cy, on ? colors::kModal : colors::kTitle, bg, MC_DATUM);
      }
    }

    void draw_month_end(TFT_eSprite& g) {
      char title[40], buf[12][12], tot[24], pts[12], who[40];
      const char* lines[12][2];
      int n = 0;
      int w = game_.end_winner;
      if (w < 0) snprintf(title, sizeof(title), "引き分け");
      else snprintf(title, sizeof(title), "%sの勝ち", name_of(w));
      char kind[48];
      if (game_.end_how == EndHow::kDealtHand && w >= 0) {
        int per[12] = {}, four = -1;
        for (int i = 0; i < game_.hand_n[w]; i++) if (++per[month_of(game_.hand[w][i])] == 4) four = month_of(game_.hand[w][i]);
        if (four >= 0) {
          snprintf(title, sizeof(title), "%sの手四", name_of(w));
          snprintf(kind, sizeof(kind), "手札に%d月の札が4枚", four + 1);
        } else {
          snprintf(title, sizeof(title), "%sのくっつき", name_of(w));
          snprintf(kind, sizeof(kind), "手札が同じ月2枚ずつ4組");
        }
        lines[n][0] = "配られた手札で勝ち"; lines[n][1] = ""; n++;
        lines[n][0] = kind; lines[n][1] = "6点"; n++;
      } else if (game_.end_how == EndHow::kStop) {
        n = yaku_lines(game_.end_yaku, buf, lines, 6);
        if (game_.end_doubled7) { lines[n][0] = "7点以上"; lines[n][1] = "×2"; n++; }
        if (game_.end_doubled_koi) { lines[n][0] = "こいこい返し"; lines[n][1] = "×2"; n++; }
      }
      if (w >= 0) { snprintf(pts, sizeof(pts), "+%d点", game_.end_points); lines[n][0] = "得点"; lines[n][1] = pts; n++; }
      snprintf(who, sizeof(who), "あなた - %s", name_of(me_ ^ 1));
      snprintf(tot, sizeof(tot), "%d - %d", game_.total[me_], game_.total[me_ ^ 1]);
      lines[n][0] = who; lines[n][1] = tot; n++;
      bool last = game_.month + 1 >= game_.months;
      draw_box(g, title, lines, n, last ? "A 結果へ" : "A 次の月へ", w == me_ ? colors::kSelect : colors::kTitle);
    }

    void draw_game_end(TFT_eSprite& g) {
      int d = game_.total[me_] - game_.total[me_ ^ 1];
      char a[12], b[12];
      snprintf(a, sizeof(a), "%d点", game_.total[me_]);
      snprintf(b, sizeof(b), "%d点", game_.total[me_ ^ 1]);
      const char* lines[2][2] = {{"あなた", a}, {name_of(me_ ^ 1), b}};
      draw_box(g, d > 0 ? "あなたの勝ち！" : d < 0 ? "あなたの負け" : "引き分け", lines, 2, "A メニューへ",
               d > 0 ? colors::kSelect : colors::kTitle);
    }

    void draw_pause(TFT_eSprite& g) {
      int w = 140, h = 88, x = (kW - w) / 2, y = (SCREEN_H - h) / 2;
      g.fillRect(x, y, w, h, colors::kModal);
      g.drawRect(x, y, w, h, colors::kAccent);
      jt(g, "ポーズ", x + w / 2, y + 20, colors::kTitle, colors::kModal, MC_DATUM, 2);
      static const char* const kItems[2] = {"つづける", "やめてメニューへ"};
      for (int i = 0; i < 2; i++) {
        bool on = i == pause_sel_;
        uint16_t c = on ? colors::kAccent : colors::kLabel;
        if (on) jt(g, ">", x + 16, y + 42 + i * 18, c, colors::kModal);
        jt(g, kItems[i], x + 26, y + 42 + i * 18, c, colors::kModal);
      }
    }
};

}  // namespace koikoi
}  // namespace yomogame
