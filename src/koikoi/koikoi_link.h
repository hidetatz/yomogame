#pragma once

// KOIKOI over ESP-NOW between two yomogames. Both run the same game from
// the same seed (koikoi_rules.h is deterministic), so only the players'
// choices travel.
//
//   searching  HELLO broadcasts every kHelloMs. Seeing another yomogame's,
//              the one with the lower MAC is the host (player 0): it picks
//              the seed, the months and who deals first, and sends START
//              until the guest acknowledges it.
//   playing    each choice goes as a MOVE (a sequence number, the action,
//              and the sender's game hash before it: a different hash on
//              the other side means the games drifted apart). A MOVE is sent
//              again every kResendMs until acknowledged; they go one at a
//              time, in order. PING every kPingMs when there is nothing
//              else to send; nothing heard for kTimeoutMs: the link is lost.
//              BYE: the other player left.
//              CURSOR: while choosing between two (the card to take, stop
//              or koikoi), where this side's cursor is, with the game hash
//              it belongs to: sent as it moves and again every kCursorMs,
//              so the other side shows it live. Nothing waits for it.

#include <Arduino.h>
#include <esp_now.h>
#include <esp_random.h>

#include "../radio.h"

namespace yomogame {
namespace koikoi_link {

enum : uint8_t { kHello = 1, kStart = 2, kMove = 3, kAck = 4, kPing = 5, kBye = 6, kCursor = 7 };
static constexpr uint8_t kVersion = 2;
static constexpr uint32_t kHelloMs = 300, kStartResendMs = 200, kResendMs = 120, kPingMs = 500, kTimeoutMs = 5000, kCursorMs = 150;

struct Packet {
  uint8_t magic[2];   // 'Y', 'K'
  uint8_t version, type;
  uint32_t sid;       // the game: the host's seed (0 in HELLO)
  uint32_t seed;
  uint32_t hash;      // MOVE: the sender's game hash before the move
  uint8_t months, dealer, seq, action;
};

enum class Phase : uint8_t { kOff, kSearching, kStarting, kPlaying, kLost, kLeft };

struct Move { uint8_t action; uint32_t hash; };

struct State {
  volatile Phase phase = Phase::kOff;
  uint8_t me[6] = {}, peer[6] = {};
  bool has_peer = false, host = false;
  uint32_t sid = 0, seed = 0;
  uint8_t months = 12, dealer = 0;
  uint32_t hello_ms = 0, start_ms = 0, last_rx_ms = 0, last_tx_ms = 0;

  // received packets, from the Wi-Fi task
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  static constexpr int kRx = 16;
  Packet rx[kRx]; uint8_t rx_mac[kRx][6];
  volatile int rx_head = 0, rx_tail = 0;

  // moves out (the first not yet acknowledged) and in (not yet taken)
  static constexpr int kQ = 32;
  Move out[kQ]; int out_head = 0, out_tail = 0; uint8_t out_seq = 0;   // seq of out[out_head]
  uint32_t out_sent_ms = 0; bool out_sent = false;
  Move in[kQ]; int in_head = 0, in_tail = 0; uint8_t in_seq = 0;      // the next expected

  // this side's cursor while choosing (sel -1: not choosing), and the other's
  uint32_t cur_hash = 0; int8_t cur_sel = -1; bool cur_dirty = false; uint32_t cur_ms = 0;
  uint32_t peer_cur_hash = 0; int8_t peer_cur_sel = -1;
};

inline State& st() { static State s; return s; }

static void on_sent(const uint8_t*, esp_now_send_status_t) {}

static void on_recv(const uint8_t* mac, const uint8_t* data, int len) {
  State& s = st();
  if (len != (int)sizeof(Packet) || data[0] != 'Y' || data[1] != 'K' || data[2] != kVersion) return;
  portENTER_CRITICAL(&s.mux);
  int next = (s.rx_tail + 1) % State::kRx;
  if (next != s.rx_head) {
    memcpy(&s.rx[s.rx_tail], data, sizeof(Packet));
    memcpy(s.rx_mac[s.rx_tail], mac, 6);
    s.rx_tail = next;
  }
  portEXIT_CRITICAL(&s.mux);
}

inline void send(const uint8_t* to, uint8_t type, uint8_t seq = 0, uint8_t action = 0, uint32_t hash = 0) {
  State& s = st();
  Packet p{};
  p.magic[0] = 'Y'; p.magic[1] = 'K';
  p.version = kVersion; p.type = type;
  p.sid = s.sid; p.seed = s.seed; p.hash = hash;
  p.months = s.months; p.dealer = s.dealer; p.seq = seq; p.action = action;
  esp_now_send(to, (const uint8_t*)&p, sizeof(p));
  s.last_tx_ms = millis();
}

// Starts searching; months: what this side would host.
inline bool begin(int months) {
  State& s = st();
  s.phase = Phase::kSearching;   // before the radio: on_recv may run at once
  s.has_peer = false;
  s.sid = s.seed = 0;
  s.months = months;
  s.rx_head = s.rx_tail = 0;
  s.out_head = s.out_tail = 0; s.out_seq = 0; s.out_sent = false;
  s.in_head = s.in_tail = 0; s.in_seq = 0;
  s.cur_sel = s.peer_cur_sel = -1; s.cur_dirty = false;
  s.hello_ms = 0;
  if (!radio::begin("koikoi", on_recv, on_sent)) { s.phase = Phase::kOff; return false; }
  radio::own_mac(s.me);
  return true;
}

inline void end() {
  State& s = st();
  if (s.phase == Phase::kOff) return;
  if (s.has_peer && (s.phase == Phase::kPlaying || s.phase == Phase::kStarting))
    for (int i = 0; i < 3; i++) { send(s.peer, kBye); delay(5); }
  s.phase = Phase::kOff;
  radio::end("koikoi");
}

inline void set_peer(const uint8_t* mac) {
  State& s = st();
  memcpy(s.peer, mac, 6);
  s.has_peer = true;
  radio::add_peer(mac);
  s.host = memcmp(s.me, mac, 6) < 0;
}

// Runs the link: call every tick.
inline void poll() {
  State& s = st();
  if (s.phase == Phase::kOff) return;
  uint32_t now = millis();
  for (;;) {
    Packet p; uint8_t mac[6];
    portENTER_CRITICAL(&s.mux);
    bool any = s.rx_head != s.rx_tail;
    if (any) { p = s.rx[s.rx_head]; memcpy(mac, s.rx_mac[s.rx_head], 6); s.rx_head = (s.rx_head + 1) % State::kRx; }
    portEXIT_CRITICAL(&s.mux);
    if (!any) break;
    if (s.has_peer && memcmp(mac, s.peer, 6) != 0) continue;   // a third yomogame
    switch (p.type) {
      case kHello:
        if (s.phase != Phase::kSearching) break;
        set_peer(mac);
        if (s.host) {
          s.seed = esp_random() | 1;
          s.sid = s.seed;
          s.dealer = esp_random() & 1;
          s.phase = Phase::kStarting;
          s.start_ms = 0;
        }
        break;
      case kStart:
        if (s.phase == Phase::kSearching) {   // the host's word (it heard our HELLO)
          if (memcmp(mac, s.me, 6) > 0) break;  // only the lower MAC hosts
          set_peer(mac);
          s.sid = p.sid; s.seed = p.seed; s.months = p.months; s.dealer = p.dealer;
          s.phase = Phase::kPlaying;
        }
        if (!s.host && p.sid == s.sid) send(s.peer, kAck, 0xff);
        break;
      case kAck:
        if (p.sid != s.sid) break;
        if (s.phase == Phase::kStarting && p.seq == 0xff) s.phase = Phase::kPlaying;
        else if (s.phase == Phase::kPlaying && s.out_head != s.out_tail && p.seq == s.out_seq) {
          s.out_head = (s.out_head + 1) % State::kQ;
          s.out_seq++;
          s.out_sent = false;
        }
        break;
      case kMove:
        if (p.sid != s.sid || s.phase != Phase::kPlaying) break;
        if (p.seq == s.in_seq) {
          int next = (s.in_tail + 1) % State::kQ;
          if (next == s.in_head) break;   // full: not acknowledged, sent again
          s.in[s.in_tail] = {p.action, p.hash};
          s.in_tail = next;
          s.in_seq++;
        }
        send(s.peer, kAck, p.seq);
        break;
      case kCursor:
        if (p.sid != s.sid || s.phase != Phase::kPlaying) break;
        s.peer_cur_hash = p.hash;
        s.peer_cur_sel = (int8_t)p.action;
        break;
      case kBye:
        if (p.sid == s.sid && (s.phase == Phase::kPlaying || s.phase == Phase::kStarting)) s.phase = Phase::kLeft;
        break;
    }
    if (s.has_peer) s.last_rx_ms = now;
  }

  switch (s.phase) {
    case Phase::kSearching:
      if (now - s.hello_ms >= kHelloMs) { s.hello_ms = now; send(radio::kBroadcast, kHello); }
      break;
    case Phase::kStarting:
      if (s.host && now - s.start_ms >= kStartResendMs) { s.start_ms = now; send(s.peer, kStart); }
      if (s.start_ms && now - s.last_rx_ms > kTimeoutMs * 2) s.phase = Phase::kLost;
      break;
    case Phase::kPlaying:
      if (s.out_head != s.out_tail && (!s.out_sent || now - s.out_sent_ms >= kResendMs)) {
        const Move& m = s.out[s.out_head];
        send(s.peer, kMove, s.out_seq, m.action, m.hash);
        s.out_sent = true;
        s.out_sent_ms = now;
      }
      if (s.cur_sel >= 0 && (s.cur_dirty || now - s.cur_ms >= kCursorMs)) {
        send(s.peer, kCursor, 0, (uint8_t)s.cur_sel, s.cur_hash);
        s.cur_dirty = false;
        s.cur_ms = now;
      }
      if (now - s.last_tx_ms >= kPingMs) send(s.peer, kPing);   // nothing else sent for a while
      if (now - s.last_rx_ms > kTimeoutMs) s.phase = Phase::kLost;
      break;
    default: break;
  }
}

inline Phase phase() { return st().phase; }
inline bool host() { return st().host; }

// This side's choice, to the other side.
inline void push(uint8_t action, uint32_t hash) {
  State& s = st();
  int next = (s.out_tail + 1) % State::kQ;
  if (next == s.out_head) return;
  s.out[s.out_tail] = {action, hash};
  s.out_tail = next;
}

// Where this side's cursor is while it chooses between two (sel -1: not
// choosing); hash: the game's, so the other side shows it only on that game.
inline void cursor(uint32_t hash, int sel) {
  State& s = st();
  if (sel == s.cur_sel && hash == s.cur_hash) return;
  s.cur_sel = (int8_t)sel;
  s.cur_hash = hash;
  s.cur_dirty = sel >= 0;
}

// The other side's cursor for the game of this hash, or -1.
inline int peer_cursor(uint32_t hash) {
  State& s = st();
  return s.peer_cur_sel >= 0 && s.peer_cur_hash == hash ? s.peer_cur_sel : -1;
}

// The other side's next choice, if one has come.
inline bool pop(Move& m) {
  State& s = st();
  if (s.in_head == s.in_tail) return false;
  m = s.in[s.in_head];
  s.in_head = (s.in_head + 1) % State::kQ;
  return true;
}

}  // namespace koikoi_link
}  // namespace yomogame
