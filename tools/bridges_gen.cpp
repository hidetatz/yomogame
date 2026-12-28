// BRIDGES puzzles (src/bridges/bridges_puzzles.h): islands with numbers on a
// square board; join them with bridges, straight across or down, one or two
// between a pair, none crossing, each island's number its bridges, all the
// islands joined into one. Only puzzles with exactly one solution are kept.
//
//   g++ -O2 -std=c++17 -o /tmp/bridges_gen tools/bridges_gen.cpp
//   /tmp/bridges_gen > src/bridges/bridges_puzzles.h
//
// A puzzle: an island at random, then from a random island a bridge (one or
// two) out to a new island 2 or more cells off, again and again (a new one
// on no bridge and touching no island, not even corner to corner), then a few
// more bridges between islands that see each other. The numbers are the
// bridges. The solver below counts solutions (stopping at 2), and a puzzle it
// can't settle within its step budget is dropped; EASY's must be solved by
// reasoning alone (no guess). A puzzle that is another turned or flipped is
// left out. The same seed makes the same puzzles.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

static std::mt19937 rng(20261228);

static int rnd(int n) { return (int)(rng() % (uint32_t)n); }

struct Puzzle {
  int n;
  std::vector<int> cell, num;   // per island
};

/* ---- generation ---- */

static const int kDr[4] = {-1, 1, 0, 0}, kDc[4] = {0, 0, -1, 1};

static bool make(int n, int want, double extra, Puzzle& out) {
  int cells = n * n;
  std::vector<int> isl(cells, -1);
  std::vector<uint8_t> bh(cells, 0), bv(cells, 0);   // a bridge across / down over the cell
  std::vector<int> cell, num;
  std::vector<std::array<int, 4>> link;              // per island: the island a bridge goes to, per direction
  auto add = [&](int c) {
    isl[c] = (int)cell.size();
    cell.push_back(c);
    num.push_back(0);
    link.push_back({-1, -1, -1, -1});
  };
  auto near_island = [&](int c) {
    int r = c / n, col = c % n;
    for (int dr = -1; dr <= 1; dr++)
      for (int dc = -1; dc <= 1; dc++) {
        int rr = r + dr, cc = col + dc;
        if (rr >= 0 && rr < n && cc >= 0 && cc < n && isl[rr * n + cc] >= 0) return true;
      }
    return false;
  };
  auto bridge = [&](int a, int d, int b, int k) {
    int ra = cell[a] / n, ca = cell[a] % n;
    for (int s = 1;; s++) {
      int c = (ra + kDr[d] * s) * n + ca + kDc[d] * s;
      if (c == cell[b]) break;
      (d < 2 ? bv : bh)[c] = 1;
    }
    link[a][d] = b;
    link[b][d ^ 1] = a;
    num[a] += k;
    num[b] += k;
  };
  add(rnd(cells));
  for (int tries = 0; (int)cell.size() < want && tries < 4000; tries++) {
    int a = rnd((int)cell.size()), d = rnd(4);
    if (link[a][d] >= 0) continue;
    int r = cell[a] / n, c = cell[a] % n;
    int maxd = 0;
    for (int s = 1;; s++) {
      int rr = r + kDr[d] * s, cc = c + kDc[d] * s;
      if (rr < 0 || rr >= n || cc < 0 || cc >= n) break;
      int x = rr * n + cc;
      if (isl[x] >= 0 || bh[x] || bv[x]) break;
      maxd = s;
    }
    if (maxd < 2) continue;
    int dist = 2 + rnd(std::min(maxd, 6) - 1);
    int t = (r + kDr[d] * dist) * n + c + kDc[d] * dist;
    if (near_island(t)) continue;
    add(t);
    bridge(a, d, isl[t], 1 + rnd(2));
  }
  if ((int)cell.size() != want) return false;
  // a few more between islands that see each other, the way clear
  for (int a = 0; a < (int)cell.size(); a++)
    for (int d = 1; d < 4; d += 2) {   // down and right: each pair once
      if (link[a][d] >= 0) continue;
      int r = cell[a] / n, c = cell[a] % n, b = -1;
      bool clear = true;
      for (int s = 1;; s++) {
        int rr = r + kDr[d] * s, cc = c + kDc[d] * s;
        if (rr < 0 || rr >= n || cc < 0 || cc >= n) break;
        int x = rr * n + cc;
        if (isl[x] >= 0) { b = isl[x]; break; }
        if (bh[x] || bv[x]) clear = false;
      }
      if (b >= 0 && clear && std::uniform_real_distribution<double>(0, 1)(rng) < extra) bridge(a, d, b, 1 + rnd(2));
    }
  out.n = n;
  out.cell = cell;
  out.num = num;
  return true;
}

/* ---- solving ---- */

struct Solver {
  int n, m;                               // islands
  std::vector<int> num;
  struct Edge { int a, b; std::vector<int> cross; };
  std::vector<Edge> edges;
  std::vector<std::vector<int>> at;       // per island: its edges
  long steps = 0, budget = 0;
  int solutions = 0;
  bool guessed = false;

  explicit Solver(const Puzzle& p) : n(p.n), m((int)p.cell.size()), num(p.num), at(m) {
    std::vector<int> isl(n * n, -1);
    for (int i = 0; i < m; i++) isl[p.cell[i]] = i;
    std::vector<std::vector<int>> over(n * n);   // the edges over a cell
    std::vector<bool> across;
    for (int i = 0; i < m; i++) {
      int r = p.cell[i] / n, c = p.cell[i] % n;
      for (int d = 1; d < 4; d += 2) {
        std::vector<int> path;
        for (int s = 1;; s++) {
          int rr = r + kDr[d] * s, cc = c + kDc[d] * s;
          if (rr < 0 || rr >= n || cc < 0 || cc >= n) { path.clear(); break; }
          int x = rr * n + cc;
          if (isl[x] >= 0) {
            int e = (int)edges.size();
            edges.push_back({i, isl[x], {}});
            across.push_back(d == 3);
            at[i].push_back(e);
            at[isl[x]].push_back(e);
            for (int y : path) over[y].push_back(e);
            break;
          }
          path.push_back(x);
        }
      }
    }
    for (auto& o : over)
      for (int e : o)
        for (int f : o)
          if (across[e] != across[f]) edges[e].cross.push_back(f);
  }

  bool connected(const std::vector<int8_t>& v, bool lo_only, const std::vector<int8_t>& lo) const {
    std::vector<int> par(m);
    for (int i = 0; i < m; i++) par[i] = i;
    auto find = [&](int x) { while (par[x] != x) x = par[x] = par[par[x]]; return x; };
    for (size_t e = 0; e < edges.size(); e++)
      if ((lo_only ? lo[e] : v[e]) > 0) par[find(edges[e].a)] = find(edges[e].b);
    for (int i = 1; i < m; i++) if (find(i) != find(0)) return false;
    return true;
  }

  // Bounds narrowed until nothing changes; false: no solution here.
  bool propagate(std::vector<int8_t>& lo, std::vector<int8_t>& hi) const {
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t e = 0; e < edges.size(); e++)
        if (lo[e] > 0)
          for (int f : edges[e].cross) {
            if (lo[f] > 0) return false;
            if (hi[f] > 0) { hi[f] = 0; changed = true; }
          }
      for (int i = 0; i < m; i++) {
        int sl = 0, sh = 0;
        for (int e : at[i]) { sl += lo[e]; sh += hi[e]; }
        if (sl > num[i] || sh < num[i]) return false;
        for (int e : at[i]) {
          int nl = std::max<int>(lo[e], num[i] - (sh - hi[e]));
          int nh = std::min<int>(hi[e], num[i] - (sl - lo[e]));
          if (nl > nh) return false;
          if (nl != lo[e] || nh != hi[e]) { sl += nl - lo[e]; sh += nh - hi[e]; lo[e] = nl; hi[e] = nh; changed = true; }
        }
      }
      // the islands must still be able to join up: by the bridges that may be...
      if (!connected(hi, false, lo)) return false;
      // ...and a group joined by bridges that must be, with every number of
      // it met, is closed off: only all the islands may be that.
      std::vector<int> par(m);
      for (int i = 0; i < m; i++) par[i] = i;
      auto find = [&](int x) { while (par[x] != x) x = par[x] = par[par[x]]; return x; };
      for (size_t e = 0; e < edges.size(); e++)
        if (lo[e] > 0) par[find(edges[e].a)] = find(edges[e].b);
      std::vector<int> size(m, 0), open(m, 0);
      for (int i = 0; i < m; i++) {
        size[find(i)]++;
        int sl = 0;
        for (int e : at[i]) sl += lo[e];
        if (sl < num[i]) open[find(i)] = 1;
      }
      for (int i = 0; i < m; i++)
        if (find(i) == i && !open[i] && size[i] < m) return false;
    }
    return true;
  }

  void search(std::vector<int8_t> lo, std::vector<int8_t> hi) {
    if (solutions >= 2 || ++steps > budget) return;
    if (!propagate(lo, hi)) return;
    int pick = -1, best = 99;
    for (size_t e = 0; e < edges.size(); e++)
      if (lo[e] < hi[e]) {
        int k = (int)at[edges[e].a].size() + (int)at[edges[e].b].size();
        if (k < best) { best = k; pick = (int)e; }
      }
    if (pick < 0) {
      if (connected(lo, false, lo)) solutions++;
      return;
    }
    guessed = true;
    for (int v = lo[pick]; v <= hi[pick]; v++) {
      auto l2 = lo, h2 = hi;
      l2[pick] = h2[pick] = v;
      search(l2, h2);
    }
  }

  // 1 or 2 solutions, or 0: none, or not settled in the budget
  int count(long b) {
    budget = b;
    search(std::vector<int8_t>(edges.size(), 0), std::vector<int8_t>(edges.size(), 2));
    if (steps > budget) return 0;
    return solutions;
  }
};

/* ---- output ---- */

static std::string canon(const Puzzle& p) {
  std::string best;
  for (int t = 0; t < 8; t++) {
    std::vector<std::pair<int, int>> v;
    for (size_t i = 0; i < p.cell.size(); i++) {
      int r = p.cell[i] / p.n, c = p.cell[i] % p.n, rr = r, cc = c;
      if (t & 1) cc = p.n - 1 - cc;
      if (t & 2) rr = p.n - 1 - rr;
      if (t & 4) std::swap(rr, cc);
      v.push_back({rr * p.n + cc, p.num[i]});
    }
    std::sort(v.begin(), v.end());
    std::string s;
    for (auto& x : v) { s += (char)x.first; s += (char)x.second; }
    if (best.empty() || s < best) best = s;
  }
  return best;
}

int main() {
  struct Level { const char* name; const char* about; int n, lo, hi, count; double extra; bool no_guess; };
  const Level levels[3] = {
    {"Easy", "7x7, 10 to 14 islands", 7, 10, 14, 1000, 0.25, true},
    {"Normal", "10x10, 18 to 24 islands", 10, 18, 24, 1000, 0.30, false},
    {"Hard", "13x13, 28 to 36 islands", 13, 28, 36, 1000, 0.30, false},
  };
  printf("// Generated by tools/bridges_gen.cpp: do not edit.\n#pragma once\n#include <stdint.h>\n\n");
  printf("// A puzzle: its islands' count, then each island's cell (row * size + col)\n");
  printf("// and number; k<Size>At: where each puzzle starts in k<Size>.\n");
  printf("constexpr int kBridgesMaxIslands = 36;\n\n");
  for (const Level& lv : levels) {
    std::set<std::string> seen;
    std::vector<Puzzle> got;
    long tried = 0;
    while ((int)got.size() < lv.count) {
      tried++;
      Puzzle p;
      int want = lv.lo + rnd(lv.hi - lv.lo + 1);
      if (!make(lv.n, want, lv.extra, p)) continue;
      Solver s(p);
      if (s.count(20000) != 1) continue;
      if (lv.no_guess && s.guessed) continue;
      if (!seen.insert(canon(p)).second) continue;
      got.push_back(p);
    }
    fprintf(stderr, "%s: %zu of %ld made\n", lv.name, got.size(), tried);
    printf("// %s\nstatic const uint8_t kBridges%s[] = {\n", lv.about, lv.name);
    std::vector<int> at;
    int off = 0;
    for (auto& p : got) {
      at.push_back(off);
      printf("  %zu,", p.cell.size());
      for (size_t i = 0; i < p.cell.size(); i++) printf(" %d,%d,", p.cell[i], p.num[i]);
      printf("\n");
      off += 1 + 2 * (int)p.cell.size();
    }
    printf("};\nstatic const uint32_t kBridges%sAt[] = {\n", lv.name);
    for (size_t i = 0; i < at.size(); i++) printf("%s%d,%s", i % 16 == 0 ? "  " : " ", at[i], i % 16 == 15 ? "\n" : "");
    printf("\n};\n\n");
  }
}
