#pragma once

// SNES two-player over ESP-NOW, between two yomogames running the same game
// (NES two-player too, nes/nes_scene.h: the same protocol, its pads 8 bits).
// Turned on from the in-game menu (both volume buttons, SnesScene::run_menu).
//
// Lockstep: both devices run the same game from the same state, and every
// frame both emulate on the same two controllers, so they stay in the same
// state without sending any of it. Only the buttons travel: each device
// reads its own every frame and sends them for kDelay frames ahead (the
// input delay hides the radio's round trip, ~3ms typical, ~50ms worst seen).
// A frame runs once both sides' buttons for it are in; until then the
// emulation waits. The host is controller 1, the guest controller 2.
//
// Phases:
//   searching  HELLO broadcasts (the ROM's hash and name, how long we have
//              been searching) twice a second. The first other yomogame
//              running the same ROM is the peer. The one that turned
//              two-player on first is the host (player 1, its save is the
//              game's): the side with the lower MAC decides and says so in
//              its HELLO, so the two never disagree.
//   sync       the host sends its cart RAM (the save) in chunks, one at a
//              time, each acknowledged (a save of 8KB: ~40 chunks, ~0.2s).
//   session    both reset the game with that cart RAM and run in lockstep
//              (session id: the host's random number; packets of another
//              session are ignored). BYE ends it at once; silence for
//              kPeerTimeoutMs too.
//
// An INPUT packet carries the sender's last kWin frames of buttons, so a lost
// one is covered by the next. A side waiting for the other resends its last
// packet every kResendUs, in case it is the one the other side is waiting on.
// Every kHashEvery frames each side hashes its game state
// (snescore_state_hash) and sends it along: different hashes for a frame
// mean the two games have drifted apart (a desync), which the log reports.

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_now.h>

#include "../radio.h"

namespace yomogame {
namespace snes_link {

enum : uint8_t { kHello = 1, kInput = 2, kChunk = 3, kAck = 4, kBye = 5 };
static constexpr uint8_t kVersion = 2;
static constexpr int kDelay = 3;          // frames from reading the buttons to using them
static constexpr int kWin = 12;           // frames of buttons per INPUT (> 2 * kDelay)
static constexpr int kRing = 64;          // frames of buttons kept
static constexpr uint32_t kResendUs = 4000;
static constexpr uint32_t kHelloMs = 500;
static constexpr uint32_t kPeerTimeoutMs = 3000;
static constexpr uint32_t kHashEvery = 60;
static constexpr int kHashKeep = 8;
static constexpr int kChunkBytes = 200;
static constexpr uint32_t kChunkResendMs = 15;

struct Header {
  uint8_t magic[2];   // 'Y', 'S'
  uint8_t version, type;
};

struct Hello {
  Header h;
  uint32_t rom_hash;
  uint32_t searching_ms;   // since two-player was turned on
  uint8_t decision;        // the decider's: 0 none yet, 1 the sender is host, 2 the receiver is
  uint8_t to[6];           // ... for this MAC
  uint8_t pad;
  char name[32];
};

struct Input {
  Header h;
  uint32_t sid;             // session
  uint32_t last;            // the frame of pads[kWin - 1]
  uint16_t pads[kWin];
  uint32_t hash_frame;      // the sender's latest state hash, and its frame
  uint32_t hash;            // (hash_frame = UINT32_MAX: none yet)
};

struct Chunk {
  Header h;
  uint32_t sid;
  uint32_t offset, total;
  uint16_t len;
  uint8_t data[kChunkBytes];
};

struct Ack {
  Header h;
  uint32_t sid;
  uint32_t next;   // bytes received in order
};

struct Bye {
  Header h;
  uint32_t sid;
};

enum class Phase { Off, Searching, Sync, Session };

struct State {
  volatile Phase phase = Phase::Off;
  uint32_t rom_hash = 0;
  char name[32] = {};
  uint32_t on_ms = 0;          // two-player turned on
  uint32_t hello_ms = 0;
  uint8_t me[6] = {};

  // pairing (Wi-Fi task writes, until paired)
  uint8_t peer[6] = {};
  volatile bool has_peer = false;
  volatile bool role_known = false;
  volatile bool host = false;
  volatile uint32_t peer_seen_ms = 0;
  char peer_name[33] = {};
  char other_name[33] = {};             // a yomogame nearby running another game
  volatile uint32_t other_seen_ms = 0;

  // sync
  volatile uint32_t sid = 0;
  const uint8_t* tx_data = nullptr;     // host: the save being sent
  uint32_t tx_total = 0;
  volatile uint32_t tx_acked = 0;
  volatile bool tx_any_ack = false;      // (an empty save is across once acknowledged)
  uint32_t tx_sent_ms = 0, tx_sent_off = UINT32_MAX;
  uint8_t* rx_buf = nullptr;            // guest: the save coming in
  uint32_t rx_cap = 0;
  volatile uint32_t rx_got = 0, rx_total = UINT32_MAX;
  volatile bool rx_done = false;

  // session: ours (emulation task), frames kDelay..local_last
  uint16_t local[kRing] = {};
  uint32_t local_last = kDelay - 1;
  Input last_sent{};
  uint32_t sent_us = 0;
  // theirs (Wi-Fi task), frames kDelay..remote_next - 1
  volatile uint16_t remote[kRing] = {};
  volatile uint32_t remote_next = kDelay;
  volatile bool bye = false;

  // state hashes
  uint32_t my_hash_frame[kHashKeep] = {};
  uint32_t my_hash[kHashKeep] = {};
  uint32_t my_last_frame = UINT32_MAX, my_last_hash = 0;
  volatile uint32_t peer_hash_frame = UINT32_MAX, peer_hash = 0;
  uint32_t checked_frame = UINT32_MAX;

  // stats since the last log
  uint32_t stalls = 0, stall_us = 0, stall_max_us = 0, resends = 0;
  volatile uint32_t rx = 0, send_fail = 0;
  // this session
  uint32_t hash_checks = 0, hash_mismatches = 0, first_mismatch = UINT32_MAX;
};

static State st;

static void header(Header& h, uint8_t type) {
  h.magic[0] = 'Y';
  h.magic[1] = 'S';
  h.version = kVersion;
  h.type = type;
}

static bool peer_alive() { return st.has_peer && millis() - st.peer_seen_ms < kPeerTimeoutMs; }

static void on_sent(const uint8_t* mac, esp_now_send_status_t status) {
  if (status != ESP_NOW_SEND_SUCCESS && memcmp(mac, radio::kBroadcast, 6) != 0) st.send_fail++;
}

static void send_ack() {
  Ack a{};
  header(a.h, kAck);
  a.sid = st.sid;
  a.next = st.rx_got;
  esp_now_send(st.peer, (const uint8_t*)&a, sizeof(a));
}

// Wi-Fi task.
static void on_hello(const uint8_t* mac, const Hello& h) {
  if (h.rom_hash != st.rom_hash) {   // another game: worth a word in the menu
    memcpy(st.other_name, h.name, 32);
    st.other_name[32] = '\0';
    st.other_seen_ms = millis();
    return;
  }
  if (!st.has_peer) {
    if (st.phase != Phase::Searching) return;
    memcpy(st.peer, mac, 6);
    radio::add_peer(mac);
    memcpy(st.peer_name, h.name, 32);
    st.peer_name[32] = '\0';
    st.role_known = false;
    st.has_peer = true;
    Serial.printf("[snes2p] peer %02X:%02X:%02X:%02X:%02X:%02X\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  }
  if (memcmp(mac, st.peer, 6) != 0) return;
  st.peer_seen_ms = millis();
  if (st.role_known) return;
  if (memcmp(st.me, mac, 6) < 0) {
    // we decide: whoever turned two-player on first hosts (a tie: us)
    st.host = millis() - st.on_ms >= h.searching_ms;
    st.role_known = true;
  } else if (h.decision && memcmp(h.to, st.me, 6) == 0) {
    st.host = h.decision == 2;
    st.role_known = true;
  }
  if (st.role_known) Serial.printf("[snes2p] we are player %d\n", st.host ? 1 : 2);
}

static void on_recv(const uint8_t* mac, const uint8_t* data, int len) {
  if (st.phase == Phase::Off || len < (int)sizeof(Header) || data[0] != 'Y' || data[1] != 'S' || data[2] != kVersion) return;
  if (data[3] == kHello) {
    if (len == (int)sizeof(Hello)) {
      Hello h;
      memcpy(&h, data, sizeof(h));
      on_hello(mac, h);
    }
    return;
  }
  if (!st.has_peer || memcmp(mac, st.peer, 6) != 0) return;
  st.peer_seen_ms = millis();
  st.rx++;
  switch (data[3]) {
    case kChunk: {   // guest: the host's save
      if (len != (int)sizeof(Chunk) || st.phase == Phase::Off) break;
      Chunk c;
      memcpy(&c, data, sizeof(c));
      if (!st.role_known) { st.host = false; st.role_known = true; }   // the sender hosts
      if (st.host) break;
      if (c.sid != st.sid) {   // a new transfer
        if (st.phase == Phase::Session || c.total > st.rx_cap) break;
        st.sid = c.sid;
        st.rx_got = 0;
        st.rx_total = c.total;
        st.rx_done = false;
        st.phase = Phase::Sync;
      }
      if (c.offset == st.rx_got && c.len <= kChunkBytes && c.offset + c.len <= st.rx_total) {
        memcpy(st.rx_buf + c.offset, c.data, c.len);
        st.rx_got += c.len;
      }
      if (st.rx_got == st.rx_total) st.rx_done = true;
      send_ack();
      break;
    }
    case kAck: {   // host
      if (len != (int)sizeof(Ack)) break;
      Ack a;
      memcpy(&a, data, sizeof(a));
      if (a.sid != st.sid) break;
      if (a.next > st.tx_acked) st.tx_acked = a.next;
      st.tx_any_ack = true;
      break;
    }
    case kInput: {
      if (len != (int)sizeof(Input) || st.phase != Phase::Session) break;
      Input p;
      memcpy(&p, data, sizeof(p));
      if (p.sid != st.sid) break;
      // take the frames that continue ours, in order
      uint32_t first = p.last - (kWin - 1);
      for (int i = 0; i < kWin; i++) {
        uint32_t f = first + i;
        if (f == st.remote_next && f >= (uint32_t)kDelay) {
          st.remote[f % kRing] = p.pads[i];
          st.remote_next = f + 1;
        }
      }
      if (p.hash_frame != UINT32_MAX) { st.peer_hash = p.hash; st.peer_hash_frame = p.hash_frame; }
      break;
    }
    case kBye: {
      if (len != (int)sizeof(Bye)) break;
      Bye b;
      memcpy(&b, data, sizeof(b));
      if (b.sid == st.sid || st.phase != Phase::Session) st.bye = true;
      break;
    }
    default:
      break;
  }
}

// Two-player on: the radio up, searching. rom_hash/name: this game;
// sram_size: its cart RAM's (the host's save comes in a buffer that big).
inline bool begin(uint32_t rom_hash, const char* name, uint32_t sram_size) {
  if (st.phase != Phase::Off) return true;
  if (sram_size > st.rx_cap) {
    if (st.rx_buf) heap_caps_free(st.rx_buf);
    st.rx_buf = (uint8_t*)heap_caps_malloc(sram_size ? sram_size : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    st.rx_cap = st.rx_buf ? sram_size : 0;
    if (!st.rx_buf) return false;
  }
  st.rom_hash = rom_hash;
  memset(st.name, 0, sizeof(st.name));
  strncpy(st.name, name, sizeof(st.name) - 1);
  st.has_peer = st.role_known = st.host = false;
  st.sid = 0;
  st.rx_done = false;
  st.rx_got = 0;
  st.rx_total = UINT32_MAX;
  st.tx_data = nullptr;
  st.bye = false;
  st.on_ms = millis();
  st.phase = Phase::Searching;   // before the radio: on_recv may run at once
  if (!radio::begin("snes2p", on_recv, on_sent)) { st.phase = Phase::Off; return false; }
  radio::own_mac(st.me);
  st.hello_ms = millis() - kHelloMs;
  return true;
}

// Two-player off: tells the other side (a few times: it may miss one), the radio down.
inline void end() {
  if (st.phase == Phase::Off) return;
  if (st.has_peer) {
    Bye b{};
    header(b.h, kBye);
    b.sid = st.sid;
    for (int i = 0; i < 3; i++) { esp_now_send(st.peer, (const uint8_t*)&b, sizeof(b)); delay(5); }
  }
  st.phase = Phase::Off;
  st.has_peer = false;
  radio::end("snes2p");
}

inline Phase phase() { return st.phase; }
inline bool paired() { return st.has_peer && st.role_known; }
inline bool host() { return st.host; }
inline uint32_t session_id() { return st.sid; }   // the same on both sides, once synced
inline const char* peer_name() { return st.peer_name; }
inline bool peer_gone() { return !peer_alive() || st.bye; }
// a yomogame nearby running another game (its file name), or nullptr
inline const char* other_game() { return millis() - st.other_seen_ms < kPeerTimeoutMs && st.other_name[0] ? st.other_name : nullptr; }

// HELLO twice a second; while searching, forgets a peer gone quiet.
inline void tick() {
  if (st.phase == Phase::Off) return;
  uint32_t now = millis();
  if (st.phase != Phase::Session && st.has_peer && (!peer_alive() || st.bye)) {
    st.bye = false;
    st.has_peer = false;   // search again
    st.phase = Phase::Searching;
  }
  if (now - st.hello_ms < kHelloMs) return;
  st.hello_ms = now;
  Hello h{};
  header(h.h, kHello);
  h.rom_hash = st.rom_hash;
  h.searching_ms = now - st.on_ms;
  if (st.has_peer && st.role_known && memcmp(st.me, st.peer, 6) < 0) {
    h.decision = st.host ? 1 : 2;
    memcpy(h.to, st.peer, 6);
  }
  memcpy(h.name, st.name, sizeof(h.name));
  esp_now_send(radio::kBroadcast, (const uint8_t*)&h, sizeof(h));
}

// Host: starts sending the save (data stays ours until sync_sent()).
inline void sync_begin(const uint8_t* data, uint32_t size) {
  st.sid = esp_random() | 1;
  st.tx_data = data;
  st.tx_total = size;
  st.tx_acked = 0;
  st.tx_any_ack = false;
  st.tx_sent_off = UINT32_MAX;
  st.phase = Phase::Sync;
}

// Host, repeatedly: sends the next chunk (again, if unanswered); true once
// the guest has all of it.
inline bool sync_step() {
  uint32_t off = st.tx_acked;
  // until acknowledged, even an empty save (Panel de Pon has none): the
  // guest may not know us yet and drop the first chunks
  if (st.tx_any_ack && off >= st.tx_total) return true;
  uint32_t now = millis();
  if (off != st.tx_sent_off || now - st.tx_sent_ms >= kChunkResendMs) {
    Chunk c{};
    header(c.h, kChunk);
    c.sid = st.sid;
    c.offset = off;
    c.total = st.tx_total;
    c.len = (uint16_t)(st.tx_total - off < (uint32_t)kChunkBytes ? st.tx_total - off : kChunkBytes);
    if (c.len) memcpy(c.data, st.tx_data + off, c.len);
    esp_now_send(st.peer, (const uint8_t*)&c, sizeof(c));
    st.tx_sent_off = off;
    st.tx_sent_ms = now;
  }
  return false;
}

// Sync progress, 0..1 (either side).
inline float sync_progress() {
  if (st.host) return st.tx_total ? (float)st.tx_acked / st.tx_total : 0.0f;
  return st.rx_total && st.rx_total != UINT32_MAX ? (float)st.rx_got / st.rx_total : 0.0f;
}

// Guest: the host's save is all in (rx_data, rx_size).
inline bool sync_received() { return !st.host && st.rx_done; }
inline const uint8_t* rx_data() { return st.rx_buf; }
inline uint32_t rx_size() { return st.rx_total; }

static void send_input() {
  Input& p = st.last_sent;
  header(p.h, kInput);
  p.sid = st.sid;
  p.last = st.local_last;
  for (int i = 0; i < kWin; i++) {
    uint32_t f = st.local_last - (kWin - 1) + i;
    p.pads[i] = ((int32_t)f >= kDelay) ? st.local[f % kRing] : 0;
  }
  p.hash_frame = st.my_last_frame;
  p.hash = st.my_last_hash;
  esp_now_send(st.peer, (const uint8_t*)&p, sizeof(p));
  st.sent_us = micros();
}

// Both, once synced: from frame 0 of a fresh session.
inline void session_begin() {
  st.local_last = kDelay - 1;
  st.remote_next = kDelay;
  st.my_last_frame = UINT32_MAX;
  st.peer_hash_frame = UINT32_MAX;
  st.checked_frame = UINT32_MAX;
  memset(st.my_hash_frame, 0xff, sizeof(st.my_hash_frame));
  st.hash_checks = st.hash_mismatches = 0;
  st.first_mismatch = UINT32_MAX;
  st.bye = false;
  st.phase = Phase::Session;
  Serial.printf("[snes2p] session %08x: player %d\n", (unsigned)st.sid, st.host ? 1 : 2);
}

// Emulation task, once a frame (once only per frame): our buttons now,
// which both sides use kDelay frames later.
inline void submit(uint32_t frame, uint16_t pad) {
  uint32_t f = frame + kDelay;
  st.local[f % kRing] = pad;
  st.local_last = f;
  send_input();
  tick();
}

enum class Wait { Ready, Gone, Stopped };

// Emulation task: waits until both sides' buttons for frame are in, then
// gives them as controller 1 and 2. Gone: the other side left (BYE, or
// silent for kPeerTimeoutMs). stop(waited_us) is asked while waiting:
// true gives up for now (Stopped), to come back for the same frame.
template <typename Stop>
inline Wait inputs(uint32_t frame, uint16_t* p1, uint16_t* p2, Stop stop) {
  uint16_t mine = 0, theirs = 0;
  if (frame >= (uint32_t)kDelay) {
    if ((int32_t)(st.remote_next - frame) <= 0) {
      uint32_t t0 = micros();
      st.stalls++;
      while ((int32_t)(st.remote_next - frame) <= 0) {
        if (peer_gone()) return Wait::Gone;
        if (stop(micros() - t0)) return Wait::Stopped;
        if (micros() - st.sent_us >= kResendUs) { send_input(); st.resends++; }
        tick();
        delayMicroseconds(50);
      }
      uint32_t waited = micros() - t0;
      st.stall_us += waited;
      if (waited > st.stall_max_us) st.stall_max_us = waited;
    }
    mine = st.local[frame % kRing];
    theirs = st.remote[frame % kRing];
  }
  if (st.bye) return Wait::Gone;
  *p1 = st.host ? mine : theirs;
  *p2 = st.host ? theirs : mine;
  return Wait::Ready;
}

// Emulation task, after a frame every kHashEvery: our state hash for it.
inline void record_hash(uint32_t frame, uint32_t hash) {
  int i = (frame / kHashEvery) % kHashKeep;
  st.my_hash_frame[i] = frame;
  st.my_hash[i] = hash;
  st.my_last_frame = frame;
  st.my_last_hash = hash;
}

// Emulation task: compare the other side's latest hash with ours for that frame.
inline void check_hash() {
  uint32_t f = st.peer_hash_frame, h = st.peer_hash;
  if (f == UINT32_MAX || f == st.checked_frame) return;
  int i = (f / kHashEvery) % kHashKeep;
  if (st.my_hash_frame[i] != f) return;   // ours for it not yet made (or long gone)
  st.checked_frame = f;
  st.hash_checks++;
  if (st.my_hash[i] != h) {
    if (st.hash_mismatches++ == 0) st.first_mismatch = f;
    Serial.printf("[snes2p] DESYNC at frame %u: ours %08x, theirs %08x\n", (unsigned)f, (unsigned)st.my_hash[i], (unsigned)h);
  }
}

template <typename Log>
inline void log_stats(Log log, uint32_t frames) {
  if (st.phase != Phase::Session) return;
  log("[snes2p] player %d, %s, %u frames: %u stalls (%.1f ms, max %.1f ms), %u resends, rx %u, send fail %u; "
      "state checks %u, desyncs %u",
      st.host ? 1 : 2, peer_alive() ? "peer ok" : "NO PEER", (unsigned)frames, (unsigned)st.stalls, st.stall_us / 1000.0f,
      st.stall_max_us / 1000.0f, (unsigned)st.resends, (unsigned)st.rx, (unsigned)st.send_fail,
      (unsigned)st.hash_checks, (unsigned)st.hash_mismatches);
  if (st.hash_mismatches) log(" (first at frame %u)", (unsigned)st.first_mismatch);
  log("\n");
  st.stalls = st.stall_us = st.stall_max_us = st.resends = 0;
  st.rx = st.send_fail = 0;
}

}  // namespace snes_link
}  // namespace yomogame
