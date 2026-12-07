#pragma once

// Game Boy link cable over ESP-NOW, between two yomogames (-D GB_LINK).
//
// The cable is plugged in from the in-game menu (both volume buttons, see
// GbScene::run_menu): begin_radio() starts Wi-Fi, end_radio() stops it
// again, so it costs no power or RAM until then. With the radio off the
// game sees an unplugged cable: a master reads 0xFF, a slave waits.
//
// A link transfer is one byte each way, clocked by one side (the master: SC
// = 0x81) while the other waits on the external clock (SC = 0x80). Here:
//
//   master  gb_serial_tx (game starts a transfer)  -> XFER {seq, its SB}
//   slave   on XFER, if its game is waiting on the clock (SC = 0x80) and has
//           taken in the last byte: gb_serial_ext_clock() swaps the byte in
//           and returns its SB  -> REPLY {seq, SB}
//           otherwise  -> BUSY {seq}
//   master  gb_serial_rx (the transfer's 8 bit times are up): waits for the
//           REPLY, resending XFER every kResendUs while nothing comes back
//           (for as long as the peer is alive). On BUSY it asks again every
//           kBusyRetryUs; still BUSY after kBusyGiveUpUs, it sends ABORT
//           and waits for the slave's verdict: ABORTED (the game reads 0xFF,
//           as with no cable) or, if the slave took the byte in after all,
//           its REPLY. The two sides never disagree on whether a byte went
//           through: a master that gave up on a byte the slave had taken in
//           put the streams one byte apart (a second trade, garbled names).
//   slave   remembers the last accepted and the last aborted seq: a repeated
//           XFER gets the same REPLY, a late one for an aborted seq ABORTED,
//           one older than either is dropped.
//
// Why BUSY: the two emulators don't run in step. On a cable, the master's
// game waits long enough between bytes for the slave's game to take each in
// and arm the next; here the slave's emulator does a frame's work in a few
// ms and then sleeps, so the next byte can arrive before the slave's game
// has seen the last. Answering then with 0xFF, or overwriting the byte not
// yet taken in, drops or repeats bytes in the stream (traded Pokemon came
// out garbled). With BUSY the master's game waits, in real time, until the
// slave's game is ready: every byte of the stream goes through once.
// "Ready" is SC = 0x80 *and* SERIAL_EXT_GUARD cycles of the slave's game
// since the last byte (gb_serial_ext_ready): a game that re-arms SC in its
// serial interrupt (Pokemon) does so with the byte it already had, and puts
// the next in place from its main loop after. Without the gap the stream
// itself stayed in step (0 mismatches) but the game's data did not: a third
// trade still garbled the OT name.
//
// The slave answers from the Wi-Fi task, so a ready slave costs the master
// one round trip (~3ms measured) per byte. Both sides may be masters at once
// (some games start that way): each then answers the other with BUSY, and
// both give up after kBusyGiveUpUs and read 0xFF, as two masters on a cable
// read nothing from each other.
//
// Pairing: each side broadcasts HELLO (with its game's title) twice a second
// and takes the first other yomogame it hears as its peer (until that one is
// silent for kPeerTimeoutMs). XFER/REPLY go unicast to the peer, so the radio
// acknowledges and retries them (broadcasts lose ~1%).

#include <Arduino.h>
#include <esp_event.h>
#include <esp_now.h>
#include <esp_wifi.h>

#define PEANUT_GB_HEADER_ONLY 1
#include "gb_config.h"
#include "peanut_gb.h"

namespace yomogame {
namespace gb {
namespace link {

enum : uint8_t { kHello = 1, kXfer = 2, kReply = 3, kBusy = 4, kAbort = 5, kAborted = 6 };

struct Packet {
  uint8_t magic[2];   // 'Y', 'G'
  uint8_t version;
  uint8_t type;
  uint32_t seq;
  uint8_t data;
  uint8_t pad[3];
  // XFER only: the master's count and hash of the byte pairs it completed
  // before this one. The slave checks them against its own (stream check).
  uint32_t done_n;
  uint32_t done_hash;
  uint32_t epoch;   // the sender's random number for this radio start: seqs compare within one
  char title[16];   // HELLO: the sender's game (cartridge header title)
};

static constexpr uint8_t kVersion = 5;
static constexpr uint32_t kResendUs = 8000;
static constexpr uint32_t kBusyRetryUs = 1000;
// longer than a frame: the slave's emulator may sleep most of one before
// it takes a byte in
#ifdef GB_LINK_BUSY_GIVEUP_US   // test builds: abort sooner, to exercise ABORT
static constexpr uint32_t kBusyGiveUpUs = GB_LINK_BUSY_GIVEUP_US;
#else
static constexpr uint32_t kBusyGiveUpUs = 40000;
#endif
static constexpr uint32_t kHelloMs = 500;
static constexpr uint32_t kPeerTimeoutMs = 3000;
static const uint8_t kBroadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

struct State {
  struct gb_s* gb = nullptr;
  volatile bool up = false;
  bool event_loop = false;
  char title[16] = {};                 // ours, sent in HELLO
  char peer_title[17] = {};            // the peer's, from its HELLO

  uint8_t peer[6] = {};
  volatile bool has_peer = false;
  volatile uint32_t peer_seen_ms = 0;

  // master side
  uint32_t seq = 0;
  volatile uint32_t wait_seq = 0;
  volatile bool reply_ready = false;
  volatile uint8_t reply = 0xFF;
  volatile bool busy = false;          // the slave said BUSY to wait_seq
  volatile uint32_t busy_since_us = 0;
  bool xfer_live = false;   // this transfer went to a peer (else: no cable)
  uint8_t xfer_out = 0xFF;
  uint32_t xfer_sent_us = 0;

  uint32_t epoch = 0;
  volatile bool aborted = false;       // the slave said ABORTED to wait_seq

  // slave side (Wi-Fi task)
  uint32_t master_epoch = 0;           // the epoch the seqs below belong to
  uint32_t slave_seq = 0;              // last accepted
  uint32_t aborted_seq = 0;            // last aborted
  bool any_seq = false;                // slave_seq / aborted_seq are set
  uint8_t slave_reply = 0xFF;

  uint32_t hello_ms = 0;

  // stats since the last log
  volatile uint32_t m_xfers = 0, m_nocable = 0, m_peer_lost = 0, m_resends = 0;
  volatile uint32_t m_busy = 0, m_aborted = 0, m_abort_late = 0;
  volatile uint32_t send_err = 0, send_fail = 0, stale = 0;
  volatile uint32_t m_wait_sum = 0, m_wait_max = 0;
  volatile uint32_t s_clocks = 0, s_busy = 0, s_dups = 0;
  // since start, never reset: bytes count and sum each way, as master
  // (sent, received) and as slave (received, sent). One side's master
  // totals equal the other's slave totals iff no byte was lost or repeated.
  uint32_t m_n = 0, m_out_sum = 0, m_in_sum = 0, m_hash = 2166136261u;
  volatile uint32_t s_n = 0, s_in_sum = 0, s_out_sum = 0, s_hash = 2166136261u;
  // stream check (slave): XFERs whose done_n/done_hash didn't match ours
  volatile uint32_t s_checked = 0, s_mismatch = 0;
  volatile uint32_t s_mm_seq = 0, s_mm_master_n = 0, s_mm_slave_n = 0;
  // the last few bytes each way, as the master saw them (out<<8 | in)
  uint16_t trace[8] = {};
  uint8_t trace_n = 0;
};

static State st;

static bool peer_alive() {
  return st.up && st.has_peer && (millis() - st.peer_seen_ms) < kPeerTimeoutMs;
}

static inline uint32_t pair_hash(uint32_t h, uint8_t master_out, uint8_t master_in) {
  return h * 16777619u ^ (uint32_t)(master_out << 8 | master_in);
}

static void send(const uint8_t* mac, uint8_t type, uint32_t seq, uint8_t data) {
  Packet p{{'Y', 'G'}, kVersion, type, seq, data, {}, st.m_n, st.m_hash, st.epoch, {}};
  if (type == kHello) memcpy(p.title, st.title, sizeof(p.title));
  if (esp_now_send(mac, (const uint8_t*)&p, sizeof(p)) != ESP_OK) st.send_err++;
}

// Wi-Fi task: a unicast the radio gave up on (no ACK after its retries).
static void on_sent(const uint8_t* mac, esp_now_send_status_t status) {
  if (status != ESP_NOW_SEND_SUCCESS && memcmp(mac, kBroadcast, 6) != 0) st.send_fail++;
}

#ifdef GB_LINK_DROP
// Test builds: lose GB_LINK_DROP percent of the received link packets.
static bool drop_it() { return (esp_random() % 100) < GB_LINK_DROP; }
#endif

static void set_peer(const uint8_t* mac) {
  if (st.has_peer) esp_now_del_peer(st.peer);
  memcpy(st.peer, mac, 6);
  esp_now_peer_info_t info{};
  memcpy(info.peer_addr, mac, 6);
  info.channel = 0;
  info.ifidx = WIFI_IF_STA;
  info.encrypt = false;
  esp_now_add_peer(&info);
  st.has_peer = true;
  Serial.printf("[gblink] peer %02X:%02X:%02X:%02X:%02X:%02X\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

// Wi-Fi task.
static void on_recv(const uint8_t* mac, const uint8_t* data, int len) {
  if (!st.up || len != (int)sizeof(Packet)) return;
  Packet p;
  memcpy(&p, data, sizeof(p));
  if (p.magic[0] != 'Y' || p.magic[1] != 'G' || p.version != kVersion) return;

  bool from_peer = st.has_peer && memcmp(mac, st.peer, 6) == 0;
  if (!from_peer) {
    // a new peer only by its HELLO, and only if the current one went quiet
    if (p.type != kHello || peer_alive()) return;
    set_peer(mac);
  }
  st.peer_seen_ms = millis();
  if (p.type == kHello) {
    int n = 0;
    for (; n < 16 && p.title[n]; n++) st.peer_title[n] = (p.title[n] >= 32 && p.title[n] < 127) ? p.title[n] : ' ';
    while (n > 0 && st.peer_title[n - 1] == ' ') n--;
    st.peer_title[n] = '\0';
  }
#ifdef GB_LINK_DROP
  if (p.type != kHello && drop_it()) return;
#endif

  // slave: a new epoch is the other side's new boot, with its own seqs
  if ((p.type == kXfer || p.type == kAbort) && p.epoch != st.master_epoch) {
    st.master_epoch = p.epoch;
    st.any_seq = false;
  }

  switch (p.type) {
    case kAbort:
      if (!st.gb) break;
      if (st.any_seq && p.seq == st.slave_seq) {
        send(st.peer, kReply, p.seq, st.slave_reply);   // we had taken it in: that stands
      } else {
        if (!st.any_seq) st.slave_seq = p.seq - 1;
        st.aborted_seq = p.seq;
        st.any_seq = true;
        send(st.peer, kAborted, p.seq, 0);
      }
      break;
    case kXfer:
      if (!st.gb) { send(st.peer, kBusy, p.seq, 0); break; }
      if (st.any_seq && p.seq == st.aborted_seq) {   // late copy of an aborted one
        send(st.peer, kAborted, p.seq, 0);
        break;
      }
      if (st.any_seq && p.seq != st.slave_seq &&
          ((int32_t)(p.seq - st.slave_seq) < 0 || (int32_t)(p.seq - st.aborted_seq) < 0)) {
        st.stale++;   // older than one already settled: a stray copy
        break;
      }
      if (st.any_seq && p.seq == st.slave_seq) {   // our REPLY was lost: same answer again
        st.s_dups++;
      } else if (!gb_serial_ext_ready(st.gb)) {
        // SC not waiting on the clock, or the last byte not taken in yet
        st.s_busy++;
        send(st.peer, kBusy, p.seq, 0);
        break;
      } else {
        // every pair the master completed so far must be one we took part in
        st.s_checked++;
        if (p.done_n != st.s_n || p.done_hash != st.s_hash) {
          if (st.s_mismatch++ == 0) { st.s_mm_seq = p.seq; st.s_mm_master_n = p.done_n; st.s_mm_slave_n = st.s_n; }
          st.s_n = p.done_n;   // resync, to count later breaks separately
          st.s_hash = p.done_hash;
        }
        if (!st.any_seq) st.aborted_seq = p.seq - 1;
        st.slave_seq = p.seq;
        st.any_seq = true;
        st.slave_reply = gb_serial_ext_clock(st.gb, p.data);
        st.s_clocks++;
        st.s_n++;
        st.s_hash = pair_hash(st.s_hash, p.data, st.slave_reply);
        st.s_in_sum += p.data;
        st.s_out_sum += st.slave_reply;
      }
      send(st.peer, kReply, p.seq, st.slave_reply);
      break;
    case kReply:
      if (p.seq == st.wait_seq) {
        st.reply = p.data;
        st.reply_ready = true;
      }
      break;
    case kBusy:
      if (p.seq == st.wait_seq && !st.reply_ready) {
        if (!st.busy) st.busy_since_us = micros();
        st.busy = true;
      }
      break;
    case kAborted:
      if (p.seq == st.wait_seq && !st.reply_ready) st.aborted = true;
      break;
    default:
      break;
  }
}

// Emulator task (Peanut-GB): the game started an internal-clock transfer.
static void serial_tx(struct gb_s*, const uint8_t out) {
  st.xfer_out = out;
  st.xfer_live = peer_alive();
  if (!st.xfer_live) return;
  st.reply_ready = false;
  st.busy = false;
  st.aborted = false;
  st.wait_seq = ++st.seq;
  st.xfer_sent_us = micros();
  send(st.peer, kXfer, st.seq, out);
}

// Emulator task: the transfer's time is up; hand the game the other side's byte.
static enum gb_serial_rx_ret_e serial_rx(struct gb_s*, uint8_t* in) {
  if (!st.xfer_live) { st.m_nocable++; return GB_SERIAL_RX_NO_CONNECTION; }
  uint32_t last_send = st.xfer_sent_us;
  bool was_busy = false, aborting = false;
  for (;;) {
    if (st.reply_ready) break;
    if (st.aborted) {   // agreed with the slave: this byte did not go through
      st.m_aborted++;
      return GB_SERIAL_RX_NO_CONNECTION;   // 0xFF, as with no cable
    }
    if (!peer_alive()) {   // the other side is gone: nothing left to agree with
      st.m_peer_lost++;
      return GB_SERIAL_RX_NO_CONNECTION;
    }
    uint32_t now = micros();
    if (st.busy && !was_busy) { was_busy = true; st.m_busy++; }
    if (!aborting && st.busy && now - st.busy_since_us >= kBusyGiveUpUs) {
      aborting = true;
      send(st.peer, kAbort, st.seq, st.xfer_out);   // the first ABORT at once
      last_send = now;
    } else if (aborting) {
      if (now - last_send >= kResendUs) { send(st.peer, kAbort, st.seq, st.xfer_out); last_send = now; }
    } else if (now - last_send >= (st.busy ? kBusyRetryUs : kResendUs)) {
      send(st.peer, kXfer, st.seq, st.xfer_out);
      last_send = now;
      if (!st.busy) st.m_resends++;
    }
    delayMicroseconds(20);
  }
  if (aborting) st.m_abort_late++;   // asked to abort, but the slave had taken it in: its byte stands
  *in = st.reply;
  uint32_t waited = micros() - st.xfer_sent_us;
  st.m_xfers++;
  st.m_wait_sum += waited;
  if (waited > st.m_wait_max) st.m_wait_max = waited;
  st.trace[st.trace_n++ & 7] = (uint16_t)(st.xfer_out << 8 | *in);
  st.m_n++;
  st.m_hash = pair_hash(st.m_hash, st.xfer_out, *in);
  st.m_out_sum += st.xfer_out;
  st.m_in_sum += *in;
  return GB_SERIAL_RX_SUCCESS;
}

// Starts Wi-Fi and ESP-NOW (the cable goes in). Wi-Fi is brought up directly
// with ESP-IDF, not Arduino's WiFi.mode(): that also starts the TCP/IP stack
// and its network interfaces, which ESP-NOW doesn't use, and sizes the
// receive buffers for a network connection (4 static + 32 dynamic). A byte
// at a time needs few: ~21KB of internal RAM in all, which the GB scene
// keeps free for it (GbScene::kLinkReserve).
inline bool begin_radio() {
  if (st.up) return true;
  esp_err_t e;
  if (!st.event_loop) {
    e = esp_event_loop_create_default();   // Wi-Fi posts its events there
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { Serial.printf("[gblink] event loop: %s\n", esp_err_to_name(e)); return false; }
    st.event_loop = true;
  }
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  cfg.static_rx_buf_num = 2;
  cfg.dynamic_rx_buf_num = 8;
  cfg.tx_buf_type = 1;          // dynamic
  cfg.static_tx_buf_num = 0;
  cfg.dynamic_tx_buf_num = 8;
  cfg.cache_tx_buf_num = 4;     // can't be zero (Arduino's note)
  cfg.ampdu_rx_enable = 0;
  cfg.ampdu_tx_enable = 0;
  cfg.nvs_enable = 0;
  if ((e = esp_wifi_init(&cfg)) != ESP_OK) { Serial.printf("[gblink] wifi init: %s\n", esp_err_to_name(e)); return false; }
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  esp_wifi_set_mode(WIFI_MODE_STA);
  if ((e = esp_wifi_start()) != ESP_OK) {
    Serial.printf("[gblink] wifi start: %s\n", esp_err_to_name(e));
    esp_wifi_deinit();
    return false;
  }
  esp_wifi_set_ps(WIFI_PS_NONE);   // modem sleep would hold received packets until a beacon interval
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) {
    Serial.println("[gblink] esp_now_init failed");
    esp_wifi_stop();
    esp_wifi_deinit();
    return false;
  }
  esp_now_register_recv_cb(on_recv);
  esp_now_register_send_cb(on_sent);
  esp_now_peer_info_t info{};
  memcpy(info.peer_addr, kBroadcast, 6);
  info.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&info);
  // a fresh start: no peer yet, and a sequence the other side hasn't seen
  st.has_peer = false;
  st.peer_title[0] = '\0';
  st.seq = esp_random();
  st.epoch = esp_random() | 1;
  st.m_n = st.s_n = 0;
  st.m_hash = st.s_hash = 2166136261u;
  st.hello_ms = millis() - kHelloMs;   // say HELLO at once
  st.up = true;
  uint8_t mac[6];
  esp_wifi_get_mac(WIFI_IF_STA, mac);
  Serial.printf("[gblink] up, mac %02X:%02X:%02X:%02X:%02X:%02X, internal free %u (largest %u)\n",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  return true;
}

// Stops Wi-Fi (the cable comes out) and gives its RAM back. From the
// emulator task, between frames: no transfer of ours is in flight.
inline void end_radio() {
  if (!st.up) return;
  st.up = false;   // on_recv ignores what still comes in
  esp_now_deinit();
  esp_wifi_stop();
  esp_wifi_deinit();
  st.has_peer = false;
  st.peer_title[0] = '\0';
  Serial.printf("[gblink] down, internal free %u\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

enum class Status { Off, Searching, Connected };

inline Status status() {
  if (!st.up) return Status::Off;
  return peer_alive() ? Status::Connected : Status::Searching;
}

// The peer's game, as its HELLO gave it ("" if none yet).
inline const char* peer_title() { return st.peer_title; }

// Once the core is initialised: route its serial port through the link.
// title: the cartridge header's, sent to the other side in HELLO.
inline void attach(struct gb_s* gb, const char* title) {
  memset(st.title, 0, sizeof(st.title));
  strncpy(st.title, title, sizeof(st.title));
  st.gb = gb;
  gb_init_serial(gb, &serial_tx, &serial_rx);
  gb->serial_ext.enabled = true;
}

// Emulator task, once a frame.
inline void tick() {
  if (!st.up) return;
  uint32_t now = millis();
  if (now - st.hello_ms >= kHelloMs) {
    st.hello_ms = now;
    send(kBroadcast, kHello, 0, 0);
  }
}

// With the perf log, every ~5s.
inline void log_stats() {
  if (!st.up) return;
  uint32_t n = st.m_xfers;
  char tr[8 * 6 + 1] = {0};
  int k = st.trace_n < 8 ? st.trace_n : 8;
  for (int i = 0; i < k; i++) {
    uint16_t t = st.trace[(st.trace_n - k + i) & 7];
    snprintf(tr + i * 6, 7, "%02X>%02X ", t >> 8, t & 0xFF);
  }
  Serial.printf("[gblink] %s  master %lu (wait avg %.2f max %.2f ms, busy %lu, aborted %lu, abort-late %lu, resend %lu, "
                "peer-lost %lu, no-cable %lu)  slave %lu (busy %lu, dup %lu, stale %lu)  radio err %lu fail %lu  last %s\n",
                peer_alive() ? "peer ok" : "no peer", (unsigned long)n,
                n ? st.m_wait_sum / 1000.0f / n : 0.0f, st.m_wait_max / 1000.0f,
                (unsigned long)st.m_busy, (unsigned long)st.m_aborted, (unsigned long)st.m_abort_late,
                (unsigned long)st.m_resends, (unsigned long)st.m_peer_lost, (unsigned long)st.m_nocable,
                (unsigned long)st.s_clocks, (unsigned long)st.s_busy, (unsigned long)st.s_dups, (unsigned long)st.stale,
                (unsigned long)st.send_err, (unsigned long)st.send_fail, tr);
  Serial.printf("[gblink] stream check: %lu bytes checked, %lu mismatches",
                (unsigned long)st.s_checked, (unsigned long)st.s_mismatch);
  if (st.s_mismatch)
    Serial.printf(" (first at seq %lu: master had %lu, slave %lu)", (unsigned long)st.s_mm_seq,
                  (unsigned long)st.s_mm_master_n, (unsigned long)st.s_mm_slave_n);
  Serial.printf("; master n %lu, slave n %lu\n", (unsigned long)st.m_n, (unsigned long)st.s_n);
  st.m_xfers = st.m_nocable = st.m_peer_lost = st.m_resends = st.m_wait_sum = st.m_wait_max = 0;
  st.m_busy = st.m_aborted = st.m_abort_late = 0;
  st.send_err = st.send_fail = st.stale = 0;
  st.s_clocks = st.s_busy = st.s_dups = 0;
  st.trace_n = 0;
}

} // namespace link
} // namespace gb
} // namespace yomogame
