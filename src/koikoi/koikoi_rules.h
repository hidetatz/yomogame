#pragma once

// KOIKOI's rules: the 48 cards, a month's deal and play, the yaku and their
// points, and the CPU's choices. Plain C++ (no Arduino), deterministic from
// a seed: two yomogames playing over the radio run the same game from the
// same seed and send each other only their choices (koikoi_link.h).
//
// The rules:
// - 8 cards to each hand and 8 to the field (dealt again when the field
//   has all 4 of a month); a hand of 4 of a month, or of 4 pairs, wins the
//   month at once for 6 points.
// - A turn: a card from the hand onto the field, taking a field card of
//   its month (one of two: the player chooses; three: all of them), then
//   the deck's top card the same way (a step of its own, kDraw, so that the
//   screen can show the two one after the other).
// - A turn that makes a new yaku, or more points: stop (the month's points
//   won) or koikoi (play on). With the hand empty it stops.
// - The points: the yaku's sum; doubled at 7 or more, and doubled again
//   when the other player had called koikoi. Both hands out, no stop: no
//   points. The month's winner deals the next.
// - Yaku: GOKO (5 brights) 10, SHIKO (4, not the rain man) 8, AME-SHIKO
//   (4 with him) 7, SANKO (3, not him) 5, INOSHIKACHO (boar, deer,
//   butterflies) 5, AKATAN (3 red poem ribbons) 5, AOTAN (3 blue) 5,
//   HANAMI (curtain and sake cup) 5, TSUKIMI (moon and sake cup) 5, TANE
//   (5 animals) 1, TAN (5 ribbons) 1, KASU (10 plain) 1; each animal,
//   ribbon or plain past those 1 more.

#include <stdint.h>
#include <string.h>

namespace yomogame {
namespace koikoi {

enum Kind : uint8_t { kBright, kAnimal, kRibbon, kPlain };
enum Ribbon : uint8_t { kNoRibbon, kRedPoem, kBlue, kRedPlain };

// card = month * 4 + 0..3, months 0 (January, pine) .. 11 (December, paulownia)
struct CardInfo { Kind kind; Ribbon ribbon; };

inline CardInfo info(int c) {
  static const CardInfo t[48] = {
    {kBright, kNoRibbon}, {kRibbon, kRedPoem}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},     // pine: crane
    {kAnimal, kNoRibbon}, {kRibbon, kRedPoem}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},     // plum: warbler
    {kBright, kNoRibbon}, {kRibbon, kRedPoem}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},     // cherry: curtain
    {kAnimal, kNoRibbon}, {kRibbon, kRedPlain}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},    // wisteria: cuckoo
    {kAnimal, kNoRibbon}, {kRibbon, kRedPlain}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},    // iris: bridge
    {kAnimal, kNoRibbon}, {kRibbon, kBlue}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},        // peony: butterflies
    {kAnimal, kNoRibbon}, {kRibbon, kRedPlain}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},    // clover: boar
    {kBright, kNoRibbon}, {kAnimal, kNoRibbon}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},    // pampas: moon, geese
    {kAnimal, kNoRibbon}, {kRibbon, kBlue}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},        // chrysanthemum: cup
    {kAnimal, kNoRibbon}, {kRibbon, kBlue}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},        // maple: deer
    {kBright, kNoRibbon}, {kAnimal, kNoRibbon}, {kRibbon, kRedPlain}, {kPlain, kNoRibbon},   // willow: rain, swallow
    {kBright, kNoRibbon}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon}, {kPlain, kNoRibbon},     // paulownia: phoenix
  };
  return t[c];
}

constexpr int kCrane = 0, kCurtain = 8, kButterfly = 20, kBoar = 24, kMoon = 28, kCup = 32, kDeer = 36,
              kRain = 40, kPhoenix = 44;

inline int month_of(int c) { return c / 4; }

/* ---- yaku ---- */

enum Yaku : uint8_t { kGoko, kShiko, kAmeShiko, kSanko, kInoshikacho, kAkatan, kAotan, kHanami, kTsukimi,
                      kTane, kTan, kKasu, kYakuCount };

inline const char* yaku_name(int y) {
  static const char* const n[kYakuCount] = {"GOKO", "SHIKO", "AME-SHIKO", "SANKO", "INOSHIKACHO", "AKATAN",
                                            "AOTAN", "HANAMI", "TSUKIMI", "TANE", "TAN", "KASU"};
  return n[y];
}

// The points of each yaku the cards make (0: not made).
struct YakuList {
  uint8_t pts[kYakuCount]{};
  int total() const { int t = 0; for (uint8_t p : pts) t += p; return t; }
};

inline YakuList yaku_of(const uint8_t* cards, int n) {
  bool has[48] = {};
  int brights = 0, animals = 0, ribbons = 0, plains = 0, red = 0, blue = 0;
  for (int i = 0; i < n; i++) {
    int c = cards[i];
    has[c] = true;
    CardInfo f = info(c);
    if (f.kind == kBright) brights++;
    if (f.kind == kAnimal) animals++;
    if (f.kind == kRibbon) ribbons++;
    if (f.kind == kPlain) plains++;
    if (f.ribbon == kRedPoem) red++;
    if (f.ribbon == kBlue) blue++;
  }
  YakuList y;
  if (brights == 5) y.pts[kGoko] = 10;
  else if (brights == 4) y.pts[has[kRain] ? kAmeShiko : kShiko] = has[kRain] ? 7 : 8;
  else if (brights == 3 && !has[kRain]) y.pts[kSanko] = 5;
  if (has[kBoar] && has[kDeer] && has[kButterfly]) y.pts[kInoshikacho] = 5;
  if (red == 3) y.pts[kAkatan] = 5;
  if (blue == 3) y.pts[kAotan] = 5;
  if (has[kCurtain] && has[kCup]) y.pts[kHanami] = 5;
  if (has[kMoon] && has[kCup]) y.pts[kTsukimi] = 5;
  if (animals >= 5) y.pts[kTane] = animals - 4;
  if (ribbons >= 5) y.pts[kTan] = ribbons - 4;
  if (plains >= 10) y.pts[kKasu] = plains - 9;
  return y;
}

/* ---- the game ---- */

// xorshift32: the same on both yomogames
struct Rng {
  uint32_t s;
  uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
  int below(int n) { return (int)(next() % (uint32_t)n); }
};

enum class Phase : uint8_t {
  kPlay,       // `turn` chooses a hand card
  kPlayPick,   // ... which of two field cards its card takes
  kDraw,       // the deck's top card to be drawn (no choice: action 0, done on both sides)
  kDrawPick,   // ... which of two the drawn card takes
  kDecide,     // ... stop or koikoi
  kMonthEnd,   // the month is over (see the end fields)
  kGameEnd,    // so is the game
};

enum class EndHow : uint8_t { kStop, kDraw, kDealtHand };   // a month's end: a stop, both hands out, a dealt hand

struct Game {
  // the game
  int months{12};
  uint32_t seed{1};
  int month{0};                 // 0-based
  int total[2]{};
  int dealer{0};
  int favored{-1};              // the easy game: this player is dealt good cards (-1: no one)

  // the month
  uint8_t deck[48]; int deck_n{0};          // drawn from the end
  uint8_t hand[2][8]; int hand_n[2]{};
  uint8_t field[48]; int field_n{0};
  uint8_t taken[2][48]; int taken_n[2]{};
  int turn{0};
  Phase phase{Phase::kPlay};
  int pending{-1};              // kPlayPick / kDrawPick: the card choosing
  int drawn{-1};                // the card last drawn (for the screen), or -1
  int koi[2]{};                 // koikoi calls this month
  int last_pts[2]{};            // the yaku's points at the last stop-or-koikoi choice

  // how the month ended
  EndHow end_how{EndHow::kDraw};
  int end_winner{-1};           // -1: no one
  int end_points{0};
  YakuList end_yaku;
  bool end_doubled7{false}, end_doubled_koi{false};

  void start(uint32_t s, int m, int first_dealer) {
    seed = s;
    months = m;
    month = 0;
    total[0] = total[1] = 0;
    dealer = first_dealer;
    deal();
  }

  uint32_t hash() const {
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
    mix(month); mix(total[0]); mix(total[1]); mix(turn); mix((uint32_t)phase); mix(pending + 1);
    mix(deck_n); mix(field_n); mix(koi[0]); mix(koi[1]);
    for (int p = 0; p < 2; p++) {
      mix(hand_n[p]); mix(taken_n[p]);
      for (int i = 0; i < hand_n[p]; i++) mix(hand[p][i]);
      for (int i = 0; i < taken_n[p]; i++) mix(taken[p][i]);
    }
    for (int i = 0; i < field_n; i++) mix(field[i]);
    for (int i = 0; i < deck_n; i++) mix(deck[i]);
    return h;
  }

  YakuList yaku(int p) const { return yaku_of(taken[p], taken_n[p]); }

  // The field cards of card c's month, into out; their count.
  int matches(int c, uint8_t* out) const {
    int k = 0;
    for (int i = 0; i < field_n; i++) if (month_of(field[i]) == month_of(c)) out[k++] = field[i];
    return k;
  }

  // Is action a legal for `turn` now? (kPlay: a hand card; the picks: a
  // field card of the month; kDecide: 0 stop, 1 koikoi.)
  bool legal(int a) const {
    switch (phase) {
      case Phase::kPlay:
        for (int i = 0; i < hand_n[turn]; i++) if (hand[turn][i] == a) return true;
        return false;
      case Phase::kPlayPick:
      case Phase::kDrawPick: {
        uint8_t m[4];
        int k = matches(pending, m);
        for (int i = 0; i < k; i++) if (m[i] == a) return true;
        return false;
      }
      case Phase::kDecide: return a == 0 || a == 1;
      case Phase::kDraw: return a == 0;
      default: return false;
    }
  }

  // `turn`'s action (see legal()); false and nothing done if not legal.
  bool apply(int a) {
    if (!legal(a)) return false;
    switch (phase) {
      case Phase::kPlay:
        remove(hand[turn], hand_n[turn], a);
        drawn = -1;
        if (place(a, Phase::kPlayPick)) phase = Phase::kDraw;
        break;
      case Phase::kPlayPick:
        take(pending, a);
        phase = Phase::kDraw;
        break;
      case Phase::kDraw:
        draw();
        break;
      case Phase::kDrawPick:
        take(pending, a);
        after_turn();
        break;
      case Phase::kDecide:
        if (a == 0) stop();
        else { koi[turn]++; next_turn(); }
        break;
      default: break;
    }
    return true;
  }

  // From kMonthEnd: the next month, or the game's end.
  void next_month() {
    if (phase != Phase::kMonthEnd) return;
    if (end_winner >= 0) dealer = end_winner;
    month++;
    if (month >= months) { phase = Phase::kGameEnd; return; }
    deal();
  }

 private:
  static void remove(uint8_t* a, int& n, int c) {
    for (int i = 0; i < n; i++)
      if (a[i] == c) { memmove(a + i, a + i + 1, n - i - 1); n--; return; }
  }

  // The easy game: the shuffled deck rearranged so the favored player's
  // hand holds a yaku's cards (and a few more good ones), each with a card
  // of its month on the field to take it with at once.
  void favor(Rng& r) {
    // where the deal puts the deck's cards: hands and field, from the end
    int hand_at[8], field_at[8];
    for (int k = 0; k < 8; k++) {
      hand_at[k] = favored == dealer ? 47 - 3 * k : 46 - 3 * k;
      field_at[k] = 45 - 3 * k;
    }
    static const uint8_t kSets[][3] = {
      {kBoar, kDeer, kButterfly},   // ino-shika-cho
      {1, 5, 9},                    // the red poem ribbons
      {21, 33, 37},                 // the blue ribbons
      {kCurtain, kCup, kCrane},     // hanami, and a bright
      {kMoon, kCup, kCrane},        // tsukimi, and a bright
      {kCrane, kCurtain, kMoon},    // three brights
    };
    static const uint8_t kGood[] = {kCrane, kCurtain, kMoon, kPhoenix, kCup, kBoar, kDeer, kButterfly, 1, 5, 9, 21, 33, 37};
    uint8_t want[4];
    int nw = 0;
    const uint8_t* set = kSets[r.below(6)];
    for (int i = 0; i < 3; i++) want[nw++] = set[i];
    for (int tries = 0; nw < 4 && tries < 20; tries++) {   // one more, of another month
      uint8_t c = kGood[r.below(sizeof(kGood))];
      bool ok = true;
      for (int i = 0; i < nw; i++) ok &= month_of(c) != month_of(want[i]);
      if (ok) want[nw++] = c;
    }
    auto pos = [&](int c) { for (int i = 0; i < 48; i++) if (deck[i] == c) return i; return -1; };
    auto swap = [&](int a, int b) { uint8_t t = deck[a]; deck[a] = deck[b]; deck[b] = t; };
    auto wanted_month = [&](int c) { for (int i = 0; i < nw; i++) if (month_of(want[i]) == month_of(c)) return true; return false; };
    for (int i = 0; i < nw; i++) {
      // the card into the hand, in place of one of no wanted month
      int at = pos(want[i]);
      bool in_hand = false;
      for (int k = 0; k < 8; k++) in_hand |= hand_at[k] == at;
      if (!in_hand)
        for (int k = 0; k < 8; k++)
          if (!wanted_month(deck[hand_at[k]])) { swap(at, hand_at[k]); break; }
      // a card of its month on the field
      bool mate = false;
      for (int k = 0; k < 8; k++) mate |= month_of(deck[field_at[k]]) == month_of(want[i]);
      if (mate) continue;
      for (int j = 0; j < 4 && !mate; j++) {
        int c = month_of(want[i]) * 4 + j, cp = pos(c);
        bool held = false;
        for (int k = 0; k < 8; k++) held |= hand_at[k] == cp;
        if (held) continue;
        for (int k = 0; k < 8; k++)
          if (!wanted_month(deck[field_at[k]])) { swap(cp, field_at[k]); mate = true; break; }
      }
    }
  }

  void deal() {
    Rng r{seed ^ (0x9e3779b9u * (uint32_t)(month + 1))};
    if (!r.s) r.s = 1;
    for (;;) {
      for (int i = 0; i < 48; i++) deck[i] = i;
      for (int i = 47; i > 0; i--) { int j = r.below(i + 1); uint8_t t = deck[i]; deck[i] = deck[j]; deck[j] = t; }
      if (favored >= 0) favor(r);
      deck_n = 48;
      hand_n[0] = hand_n[1] = field_n = 0;
      for (int k = 0; k < 8; k++) {   // two at a time, dealer's hand first, as at a table
        hand[dealer][hand_n[dealer]++] = deck[--deck_n];
        hand[dealer ^ 1][hand_n[dealer ^ 1]++] = deck[--deck_n];
        field[field_n++] = deck[--deck_n];
      }
      int per[12] = {};
      bool four = false;
      for (int i = 0; i < field_n; i++) four |= ++per[month_of(field[i])] == 4;
      if (!four) break;
    }
    taken_n[0] = taken_n[1] = 0;
    koi[0] = koi[1] = 0;
    last_pts[0] = last_pts[1] = 0;
    pending = drawn = -1;
    turn = dealer;
    phase = Phase::kPlay;
    end_winner = -1;
    end_points = 0;
    end_yaku = YakuList();
    end_doubled7 = end_doubled_koi = false;
    // a dealt hand of 4 of a month, or 4 pairs: 6 points (the dealer's first)
    for (int k = 0; k < 2; k++) {
      int p = k == 0 ? dealer : dealer ^ 1;
      int per[12] = {};
      for (int i = 0; i < 8; i++) per[month_of(hand[p][i])]++;
      int pairs = 0;
      bool four = false;
      for (int m = 0; m < 12; m++) { pairs += per[m] / 2; four |= per[m] == 4; }
      if (four || pairs == 4) {
        end_how = EndHow::kDealtHand;
        end_winner = p;
        end_points = 6;
        total[p] += 6;
        phase = Phase::kMonthEnd;
        return;
      }
    }
  }

  // Card c (played or drawn) onto the field: taken with its match(es), or
  // left there. false: the player must choose (phase set to pick).
  bool place(int c, Phase pick) {
    uint8_t m[4];
    int k = matches(c, m);
    if (k == 0) { field[field_n++] = c; return true; }
    if (k == 2) { pending = c; phase = pick; return false; }
    taken[turn][taken_n[turn]++] = c;
    for (int i = 0; i < k; i++) { remove(field, field_n, m[i]); taken[turn][taken_n[turn]++] = m[i]; }
    return true;
  }

  void take(int c, int f) {
    remove(field, field_n, f);
    taken[turn][taken_n[turn]++] = c;
    taken[turn][taken_n[turn]++] = f;
    pending = -1;
  }

  void draw() {
    int c = deck[--deck_n];
    drawn = c;
    if (place(c, Phase::kDrawPick)) after_turn();
  }

  void after_turn() {
    pending = -1;
    int pts = yaku(turn).total();
    if (pts > last_pts[turn]) {
      last_pts[turn] = pts;
      if (hand_n[turn] == 0) { stop(); return; }
      phase = Phase::kDecide;
      return;
    }
    next_turn();
  }

  void next_turn() {
    if (hand_n[0] == 0 && hand_n[1] == 0) {
      end_how = EndHow::kDraw;
      end_winner = -1;
      end_points = 0;
      phase = Phase::kMonthEnd;
      return;
    }
    turn ^= 1;
    phase = Phase::kPlay;
  }

  void stop() {
    end_yaku = yaku(turn);
    int pts = end_yaku.total();
    end_doubled7 = pts >= 7;
    if (end_doubled7) pts *= 2;
    end_doubled_koi = koi[turn ^ 1] > 0;
    if (end_doubled_koi) pts *= 2;
    end_how = EndHow::kStop;
    end_winner = turn;
    end_points = pts;
    total[turn] += pts;
    phase = Phase::kMonthEnd;
  }
};

/* ---- the CPU ---- */

namespace cpu {

// What a card is worth to have, given the cards already taken.
inline int worth(int c, const uint8_t* mine, int n) {
  CardInfo f = info(c);
  int v = f.kind == kBright ? (c == kRain ? 14 : 22) : f.kind == kAnimal ? 8 : f.kind == kRibbon ? 6 : 1;
  if (c == kBoar || c == kDeer || c == kButterfly) v += 5;
  if (c == kCup) v += 10;
  if (f.ribbon == kRedPoem || f.ribbon == kBlue) v += 4;
  // more for one that makes a yaku or more points
  uint8_t with[49];
  memcpy(with, mine, n);
  with[n] = c;
  int gain = yaku_of(with, n + 1).total() - yaku_of(mine, n).total();
  return v + gain * 18;
}

// The value of taking cards a.. for player p
inline int take_value(const Game& g, int p, const uint8_t* cards, int k) {
  int v = 0;
  for (int i = 0; i < k; i++) v += worth(cards[i], g.taken[p], g.taken_n[p]) + worth(cards[i], g.taken[p ^ 1], g.taken_n[p ^ 1]) / 2;
  return v;
}

// The easy CPU's action: it takes as little as it can, leaves good cards
// on the field, picks the poorer of two, and always calls koikoi.
inline int choose_easy(const Game& g) {
  int p = g.turn, o = p ^ 1;
  uint8_t m[4];
  switch (g.phase) {
    case Phase::kPlay: {
      int best = g.hand[p][0], best_v = -1 << 30;
      for (int i = 0; i < g.hand_n[p]; i++) {
        int c = g.hand[p][i];
        int k = g.matches(c, m), v;
        if (k == 0) {
          v = worth(c, g.taken[o], g.taken_n[o]);   // left for the other player: good
        } else {
          uint8_t all[4] = {(uint8_t)c};
          memcpy(all + 1, m, k);
          v = -take_value(g, p, all, k == 2 ? 2 : k + 1) - 20;
        }
        if (v > best_v) { best_v = v; best = c; }
      }
      return best;
    }
    case Phase::kPlayPick:
    case Phase::kDrawPick: {
      int k = g.matches(g.pending, m);
      int best = m[0], best_v = 1 << 30;
      for (int i = 0; i < k; i++) {
        int v = take_value(g, p, &m[i], 1);
        if (v < best_v) { best_v = v; best = m[i]; }
      }
      return best;
    }
    case Phase::kDecide: return 1;
    default: return 0;
  }
}

// The CPU's action for g.turn now.
inline int choose(const Game& g) {
  int p = g.turn, o = p ^ 1;
  uint8_t m[4];
  switch (g.phase) {
    case Phase::kPlay: {
      int best = g.hand[p][0], best_v = -1 << 30;
      for (int i = 0; i < g.hand_n[p]; i++) {
        int c = g.hand[p][i];
        int k = g.matches(c, m), v;
        if (k == 0) {
          // left on the field: what it'd give the other player (more if they
          // may well hold its month)
          v = -worth(c, g.taken[o], g.taken_n[o]) - 2;
          int mine_same = 0;
          for (int j = 0; j < g.hand_n[p]; j++) mine_same += j != i && month_of(g.hand[p][j]) == month_of(c);
          if (mine_same) v += 6;   // we hold its mate: likely ours later
        } else if (k == 2) {
          int a = take_value(g, p, &m[0], 1), b = take_value(g, p, &m[1], 1);
          uint8_t both[2] = {(uint8_t)c, a >= b ? m[0] : m[1]};
          v = take_value(g, p, both, 2);
        } else {
          uint8_t all[4] = {(uint8_t)c};
          memcpy(all + 1, m, k);
          v = take_value(g, p, all, k + 1);
        }
        if (v > best_v) { best_v = v; best = c; }
      }
      return best;
    }
    case Phase::kPlayPick:
    case Phase::kDrawPick: {
      int k = g.matches(g.pending, m);
      int best = m[0], best_v = -1 << 30;
      for (int i = 0; i < k; i++) {
        int v = take_value(g, p, &m[i], 1);
        if (v > best_v) { best_v = v; best = m[i]; }
      }
      return best;
    }
    case Phase::kDraw: return 0;
    case Phase::kDecide: {
      int mine = g.yaku(p).total();
      int theirs = g.yaku(o).total();
      // how near the other player is: a yaku already, or few cards left to play
      bool threat = theirs > 0 || g.hand_n[o] <= 2;
      bool koi = !threat && g.hand_n[p] >= 4 && mine < 6 && g.koi[o] == 0;
      return koi ? 1 : 0;
    }
    default: return 0;
  }
}

}  // namespace cpu

}  // namespace koikoi
}  // namespace yomogame
