#pragma once

#include <Arduino.h>
#include <Preferences.h>

#include "tetris_common.h"

// Tetris's best results, one per mode, kept in NVS ("tetris"): they survive
// power-off and reflashing (LittleFS's partition is rewritten by uploadfs).
//   ENDLESS (99999 lines): the best score of a game played to its end
//                          (game over or all the lines), not one quit.
//   150 / 40 lines:        the best time to clear them.
class TetrisRecords {
  public:
    static TetrisRecords& get() {
      static TetrisRecords r;
      return r;
    }

    // The mode's best: a score, or a time in ms; 0 when there is none yet.
    uint32_t best(GameMode m) {
      load();
      return vals_[index(m)];
    }

    // Takes a finished game; true if it set a new best (and saved it).
    bool record(const GameResult& r) {
      load();
      int i = index(r.mode);
      uint32_t v;
      if (r.mode == GameMode::L99999) {
        if (r.code == GameResultCode::Cancel || r.code == GameResultCode::Restart || r.score <= 0) return false;
        v = (uint32_t)r.score;
        if (v <= vals_[i]) return false;
      } else {
        if (r.code != GameResultCode::Clear) return false;
        v = (uint32_t)r.elapsed_ms;
        if (vals_[i] != 0 && v >= vals_[i]) return false;
      }
      vals_[i] = v;
      Preferences p;
      if (p.begin("tetris", false)) {
        p.putUInt(kKeys[i], v);
        p.end();
      }
      return true;
    }

    // "128,400" (a score), "1:23.45" (a time), or "---" when there is none.
    static void format(GameMode m, uint32_t v, char* out, size_t n) {
      if (v == 0) { snprintf(out, n, "---"); return; }
      if (m == GameMode::L99999) {
        char digits[12];
        snprintf(digits, sizeof(digits), "%u", (unsigned)v);
        size_t len = strlen(digits), o = 0;
        for (size_t k = 0; k < len && o + 1 < n; k++) {
          if (k > 0 && (len - k) % 3 == 0 && o + 1 < n) out[o++] = ',';
          if (o + 1 < n) out[o++] = digits[k];
        }
        out[o] = '\0';
      } else {
        snprintf(out, n, "%u:%02u.%02u", (unsigned)(v / 60000), (unsigned)(v / 1000 % 60), (unsigned)(v % 1000 / 10));
      }
    }

  private:
    static constexpr const char* kKeys[3] = {"best_endless", "best_150", "best_40"};
    uint32_t vals_[3]{};
    bool loaded_{false};

    static int index(GameMode m) { return m == GameMode::L99999 ? 0 : m == GameMode::L150 ? 1 : 2; }

    void load() {
      if (loaded_) return;
      loaded_ = true;
      Preferences p;
      if (!p.begin("tetris", true)) return;   // nothing saved yet
      for (int i = 0; i < 3; i++) vals_[i] = p.getUInt(kKeys[i], 0);
      p.end();
    }
};
