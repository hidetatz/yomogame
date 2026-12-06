#pragma once

// Measurement for the v3 link (design notes: ESP-NOW for GB link and SNES
// two-player). Built only with -D LINK_TEST (platformio.ini env:v2-snes-link*):
//
//   LINK_TEST=1  the Wi-Fi/ESP-NOW code is linked in but never started:
//                the static cost (IRAM, .data/.bss) the firmware pays even
//                when no one links.
//   LINK_TEST=2  ESP-NOW is started before the SNES core takes its internal
//                RAM, and every emulated frame sends a 12-byte broadcast
//                "ping" (the size of a per-frame input packet). Another
//                device running the same build answers each ping with a
//                "pong", which gives the round-trip time.
//
// stats_log() prints one line every 5s next to the SNES frame-rate log.

#if defined(LINK_TEST)

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>

namespace link_test {

struct Packet {
  uint8_t type;   // 1 = ping, 2 = pong
  uint8_t pad[3];
  uint32_t seq;
  uint32_t t_us;  // sender's micros() at the ping
};

static const uint8_t kBroadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static volatile bool started = false;
static uint32_t seq = 0;

// counters since the last stats_log()
static volatile uint32_t sent = 0, send_err = 0, send_us = 0;
static volatile int last_err = 0;
static volatile uint32_t done_ok = 0, done_fail = 0;

static void on_sent(const uint8_t* mac, esp_now_send_status_t st) {
  if (st == ESP_NOW_SEND_SUCCESS) done_ok++;
  else done_fail++;
}
static volatile uint32_t pings_in = 0, pongs_in = 0;
static volatile uint32_t rtt_sum = 0, rtt_min = UINT32_MAX, rtt_max = 0;

static void on_recv(const uint8_t* mac, const uint8_t* data, int len) {
  if (len != (int)sizeof(Packet)) return;
  Packet p;
  memcpy(&p, data, sizeof(p));
  if (p.type == 1) {
    pings_in++;
    p.type = 2;
    esp_now_send(kBroadcast, (const uint8_t*)&p, sizeof(p));
  } else if (p.type == 2) {
    uint32_t rtt = micros() - p.t_us;
    if (rtt > 1000000) return;   // the other device's ping echoed back to it, not ours
    pongs_in++;
    rtt_sum += rtt;
    if (rtt < rtt_min) rtt_min = rtt;
    if (rtt > rtt_max) rtt_max = rtt;
  }
}

// LINK_TEST=1 passes a volatile false: the code stays linked, nothing starts.
static volatile bool kStart = (LINK_TEST >= 2);

// Call before the SNES core allocates (its internal RAM goes first come,
// first served). Logs internal free before and after.
template <typename Log>
inline void begin(Log log) {
  log("[link] internal free before wifi: %u (largest %u)\n",
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  if (!kStart) return;
  WiFi.mode(WIFI_STA);
  esp_wifi_set_ps(WIFI_PS_NONE);   // modem sleep delays reception by up to a beacon interval
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) { log("[link] esp_now_init failed\n"); return; }
  esp_now_register_recv_cb(on_recv);
  esp_now_register_send_cb(on_sent);
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, kBroadcast, 6);
  peer.channel = 0;
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) { log("[link] add_peer failed\n"); return; }
  started = true;
  log("[link] esp-now up, mac %s, internal free after wifi: %u (largest %u)\n", WiFi.macAddress().c_str(),
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

// Once per emulated frame, from the emulation task.
inline void frame() {
  if (!started) return;
  Packet p{1, {}, seq++, micros()};
  uint32_t t0 = micros();
  esp_err_t e = esp_now_send(kBroadcast, (const uint8_t*)&p, sizeof(p));
  if (e == ESP_OK) sent++;
  else { send_err++; last_err = e; }
  send_us += micros() - t0;
}

template <typename Log>
inline void stats_log(Log log) {
  if (!started) return;
  uint32_t n = pongs_in;
  log("[link] sent %u (err %u last 0x%x %s, %.0f us/send), peer pings %u, pongs %u, rtt avg %.2f min %.2f max %.2f ms\n",
      (unsigned)sent, (unsigned)send_err, (unsigned)last_err, esp_err_to_name(last_err), sent ? (float)send_us / sent : 0.0f, (unsigned)pings_in, (unsigned)n,
      n ? rtt_sum / 1000.0f / n : 0.0f, n ? rtt_min / 1000.0f : 0.0f, n ? rtt_max / 1000.0f : 0.0f);
  log("[link]   send done ok %u fail %u, internal free %u (largest %u), psram free %u\n", (unsigned)done_ok,
      (unsigned)done_fail, heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
      heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  done_ok = done_fail = 0;
  sent = send_err = send_us = pings_in = pongs_in = rtt_sum = rtt_max = 0;
  rtt_min = UINT32_MAX;
}

} // namespace link_test

#endif // LINK_TEST
