// LINK puzzles (src/link/link_puzzles.h): pairs of numbers on a square board,
// each to be joined by a line, the lines together covering every cell. Only
// puzzles with exactly one solution are kept.
//
//   g++ -O2 -std=c++17 -o /tmp/link_gen tools/link_gen.cpp
//   /tmp/link_gen src/link/link_puzzles.h > /tmp/new.h && mv /tmp/new.h src/link/link_puzzles.h
//
// Given the current file, its puzzles are kept as they are (in their places:
// the cleared marks go by number) and new ones are added after them up to
// the counts below. A puzzle that is another one turned or flipped is left
// out.
//
// A puzzle: the board cut into paths (adjacent paths' ends joined at random,
// from one cell each, until the wanted number is left; every path at least 3
// long, and none touching itself), their ends the numbers. The solver below then counts solutions
// (stopping at 2); a puzzle it can't settle within its step budget is dropped.

#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

static std::mt19937 rng(20261212);

struct Puzzle {
  int n;
  std::vector<std::pair<int, int>> ends;   // cell indices, per pair
};

/* ---- generation ---- */

static bool make_cover(int n, int pairs, Puzzle& out) {
  int cells = n * n;
  std::vector<std::vector<int>> paths(cells);
  std::vector<int> owner(cells);
  for (int i = 0; i < cells; i++) { paths[i] = {i}; owner[i] = i; }
  int count = cells;
  auto is_end = [&](int c) {
    auto& p = paths[owner[c]];
    return p.front() == c || p.back() == c;
  };
  std::vector<int> order(cells);
  for (int i = 0; i < cells; i++) order[i] = i;
  int stuck = 0;
  while (count > pairs && stuck < 50) {
    std::shuffle(order.begin(), order.end(), rng);
    // shorter paths first, so few are left too short
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b) { return paths[owner[a]].size() < paths[owner[b]].size(); });
    bool merged = false;
    for (int c : order) {
      if (!is_end(c)) continue;
      int r = c / n, col = c % n;
      int nb[4], k = 0;
      if (r > 0) nb[k++] = c - n;
      if (r < n - 1) nb[k++] = c + n;
      if (col > 0) nb[k++] = c - 1;
      if (col < n - 1) nb[k++] = c + 1;
      std::shuffle(nb, nb + k, rng);
      for (int i = 0; i < k; i++) {
        int d = nb[i];
        if (owner[d] == owner[c] || !is_end(d)) continue;
        // the joined line mustn't touch itself (but at c-d): a line that
        // does can usually be routed another way, and the puzzle has
        // another solution
        bool touches = false;
        for (int x : paths[owner[c]]) {
          int xr = x / n, xc = x % n;
          for (int y : paths[owner[d]]) {
            if (x == c && y == d) continue;
            int yr = y / n, yc = y % n;
            if (abs(xr - yr) + abs(xc - yc) == 1) { touches = true; break; }
          }
          if (touches) break;
        }
        if (touches) continue;
        // join: ...c + d...
        std::vector<int> a = paths[owner[c]], b = paths[owner[d]];
        if (a.back() != c) std::reverse(a.begin(), a.end());
        if (b.front() != d) std::reverse(b.begin(), b.end());
        int keep = owner[c], drop = owner[d];
        a.insert(a.end(), b.begin(), b.end());
        paths[keep] = a;
        paths[drop].clear();
        for (int x : a) owner[x] = keep;
        count--;
        merged = true;
        break;
      }
      if (merged) break;
    }
    if (!merged) stuck++;
  }
  if (count != pairs) return false;
  out.n = n;
  out.ends.clear();
  for (auto& p : paths) {
    if (p.empty()) continue;
    if (p.size() < 3) return false;
    int a = p.front(), b = p.back();
    if (a > b) std::swap(a, b);
    out.ends.push_back({a, b});
  }
  std::sort(out.ends.begin(), out.ends.end());   // numbered in reading order
  return true;
}

/* ---- solver: grows each pair's line from its first end ---- */

struct Solver {
  int n, cells, pairs;
  std::vector<int> color;        // -1 empty
  std::vector<int> head, target;
  std::vector<bool> done;
  long steps = 0, budget;
  int solutions = 0;
  std::vector<int> nbr[144];

  Solver(const Puzzle& p, long budget) : n(p.n), cells(p.n * p.n), pairs(p.ends.size()), budget(budget) {
    color.assign(cells, -1);
    for (int i = 0; i < pairs; i++) {
      color[p.ends[i].first] = i;
      color[p.ends[i].second] = i;
      head.push_back(p.ends[i].first);
      target.push_back(p.ends[i].second);
      done.push_back(false);
    }
    for (int c = 0; c < cells; c++) {
      int r = c / n, col = c % n;
      if (r > 0) nbr[c].push_back(c - n);
      if (r < n - 1) nbr[c].push_back(c + n);
      if (col > 0) nbr[c].push_back(c - 1);
      if (col < n - 1) nbr[c].push_back(c + 1);
    }
  }

  // Can every empty cell still be covered, and every open pair still meet?
  bool feasible() {
    // an empty cell needs two ways in: empty cells, open heads or targets
    std::vector<char> open_end(cells, 0);
    for (int i = 0; i < pairs; i++)
      if (!done[i]) { open_end[head[i]] = 1; open_end[target[i]] = 1; }
    for (int c = 0; c < cells; c++) {
      if (color[c] != -1) continue;
      int ways = 0;
      for (int d : nbr[c]) ways += color[d] == -1 || open_end[d];
      if (ways < 2) return false;
    }
    // the empty regions
    std::vector<int> comp(cells, -1);
    int ncomp = 0;
    std::vector<int> stack;
    for (int c = 0; c < cells; c++) {
      if (color[c] != -1 || comp[c] != -1) continue;
      stack = {c};
      comp[c] = ncomp;
      while (!stack.empty()) {
        int x = stack.back(); stack.pop_back();
        for (int d : nbr[x])
          if (color[d] == -1 && comp[d] == -1) { comp[d] = ncomp; stack.push_back(d); }
      }
      ncomp++;
    }
    std::vector<char> served(ncomp, 0);
    for (int i = 0; i < pairs; i++) {
      if (done[i]) continue;
      bool adjacent = false;
      for (int d : nbr[head[i]]) if (d == target[i]) adjacent = true;
      // regions next to the head, and next to the target
      std::vector<int> hc, tc;
      for (int d : nbr[head[i]]) if (comp[d] >= 0) hc.push_back(comp[d]);
      for (int d : nbr[target[i]]) if (comp[d] >= 0) tc.push_back(comp[d]);
      bool reach = adjacent;
      for (int a : hc)
        for (int b : tc)
          if (a == b) { reach = true; served[a] = 1; }
      if (!reach) return false;
    }
    for (int k = 0; k < ncomp; k++)
      if (!served[k]) return false;   // a region no line can pass through
    return true;
  }

  void search() {
    if (solutions >= 2 || ++steps > budget) return;
    // the open pair with the fewest moves
    int best = -1, best_moves = 99;
    for (int i = 0; i < pairs; i++) {
      if (done[i]) continue;
      int m = 0;
      for (int d : nbr[head[i]]) m += color[d] == -1 || d == target[i];
      if (m < best_moves) { best_moves = m; best = i; }
    }
    if (best < 0) {
      for (int c = 0; c < cells; c++) if (color[c] == -1) return;
      solutions++;
      return;
    }
    if (best_moves == 0) return;
    int i = best, h = head[i];
    for (int d : nbr[h]) {
      if (d == target[i]) {
        done[i] = true;
        if (feasible()) search();
        done[i] = false;
      } else if (color[d] == -1) {
        color[d] = i;
        head[i] = d;
        if (feasible()) search();
        head[i] = h;
        color[d] = -1;
      }
      if (solutions >= 2 || steps > budget) return;
    }
  }
};

// 1: one solution; 0: none or several; -1: not settled.
static int unique(const Puzzle& p) {
  Solver s(p, 400000);
  s.search();
  if (s.steps > s.budget) return -1;
  return s.solutions == 1 ? 1 : 0;
}

// A puzzle's form the same for all its turns and flips: the smallest of the
// eight boards' number layouts (which cells pair up, in reading order).
static std::string canonical(const Puzzle& p) {
  int n = p.n;
  std::string best;
  for (int t = 0; t < 8; t++) {
    auto map = [&](int c) {
      int r = c / n, col = c % n;
      if (t & 4) std::swap(r, col);
      if (t & 1) r = n - 1 - r;
      if (t & 2) col = n - 1 - col;
      return r * n + col;
    };
    std::vector<int> mate(n * n, -1);
    for (auto& e : p.ends) { int a = map(e.first), b = map(e.second); mate[a] = b; mate[b] = a; }
    // each cell: 0 empty, else 1 + the order its pair first appears
    std::vector<int> label(n * n, -1);
    std::string key;
    int next = 1;
    for (int c = 0; c < n * n; c++) {
      if (mate[c] < 0) { key += char(0); continue; }
      if (label[c] < 0) { label[c] = label[mate[c]] = next++; }
      key += char(label[c]);
    }
    if (best.empty() || key < best) best = key;
  }
  return best;
}

// The puzzles of an array in a file this wrote: "static const LinkPuzzle name[] = {".
static std::vector<Puzzle> read_existing(const char* path, const char* name, int n) {
  std::vector<Puzzle> out;
  if (!path) return out;
  FILE* f = fopen(path, "r");
  if (!f) return out;
  char line[1024];
  std::string head = std::string("static const LinkPuzzle ") + name + "[] = {";
  bool in = false;
  while (fgets(line, sizeof(line), f)) {
    if (!in) { in = strncmp(line, head.c_str(), head.size()) == 0; continue; }
    if (line[0] == '}') break;
    Puzzle p;
    p.n = n;
    int k, off;
    if (sscanf(line, " {%d, {%n", &k, &off) != 1) continue;
    const char* q = line + off;
    for (int i = 0; i < k; i++) {
      int a, b, used;
      if (sscanf(q, "{%d,%d}%n", &a, &b, &used) != 2) break;
      p.ends.push_back({a, b});
      q += used;
      if (*q == ',') q++;
    }
    out.push_back(p);
  }
  fclose(f);
  return out;
}

int main(int argc, char** argv) {
  const char* existing = argc > 1 ? argv[1] : nullptr;
  struct Size { int n, lo, hi, want; };
  const Size sizes[3] = {{6, 5, 7, 1000}, {8, 8, 10, 1000}, {10, 12, 14, 1000}};
  const int kMaxPairs = 14;
  printf("// Generated by tools/link_gen.cpp: do not edit.\n");
  printf("#pragma once\n#include <stdint.h>\n\n");
  printf("// A puzzle: the pairs' count, then each pair's two cells (row * size + col),\n");
  printf("// %d pairs of room.\n", kMaxPairs);
  printf("constexpr int kLinkMaxPairs = %d;\n", kMaxPairs);
  printf("struct LinkPuzzle { uint8_t pairs; uint8_t ends[kLinkMaxPairs][2]; };\n\n");
  const char* names[3] = {"kLinkEasy", "kLinkNormal", "kLinkHard"};
  for (int s = 0; s < 3; s++) {
    const Size& z = sizes[s];
    std::vector<Puzzle> got = read_existing(existing, names[s], z.n);
    std::set<std::string> seen;
    for (auto& p : got) seen.insert(canonical(p));
    fprintf(stderr, "%dx%d: %zu kept\n", z.n, z.n, got.size());
    long tries = 0;
    while ((int)got.size() < z.want) {
      tries++;
      int pairs = z.lo + rng() % (z.hi - z.lo + 1);
      Puzzle p;
      if (!make_cover(z.n, pairs, p)) continue;
      if (seen.count(canonical(p))) continue;
      if (unique(p) != 1) continue;
      seen.insert(canonical(p));
      got.push_back(p);
      if (got.size() % 50 == 0) fprintf(stderr, "%dx%d: %zu (%ld tries)\n", z.n, z.n, got.size(), tries);
    }
    printf("// %dx%d, %d to %d pairs\n", z.n, z.n, z.lo, z.hi);
    printf("static const LinkPuzzle %s[] = {\n", names[s]);
    for (auto& p : got) {
      printf("  {%zu, {", p.ends.size());
      for (size_t i = 0; i < p.ends.size(); i++) printf("%s{%d,%d}", i ? "," : "", p.ends[i].first, p.ends[i].second);
      printf("}},\n");
    }
    printf("};\n\n");
  }
  return 0;
}
