#pragma once

// ESP-NOW between yomogames, shared by the GB link cable (gb/gb_link.h) and
// SNES two-player (snes/snes_link.h): Wi-Fi brought up only while a link is
// in use, and down again after.
//
// Wi-Fi is started directly with ESP-IDF, not Arduino's WiFi.mode(): that
// also starts the TCP/IP stack and its network interfaces, which ESP-NOW
// doesn't use, and sizes the receive buffers for a network connection (4
// static + 32 dynamic). A few small packets a frame need few: ~21KB of
// internal RAM in all, plus ~25KB free for it to work in (below that, sends
// fail with ESP_ERR_ESPNOW_NO_MEM).

#include <Arduino.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_now.h>
#include <esp_wifi.h>

namespace yomogame {
namespace radio {

static const uint8_t kBroadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

inline bool& up_flag() { static bool up = false; return up; }
inline bool up() { return up_flag(); }

// Starts Wi-Fi on channel 1 and ESP-NOW with the given callbacks (they run
// on the Wi-Fi task); broadcasts can be sent at once. tag names the log.
inline bool begin(const char* tag, esp_now_recv_cb_t on_recv, esp_now_send_cb_t on_sent) {
  if (up_flag()) return true;
  static bool event_loop = false;
  esp_err_t e;
  if (!event_loop) {
    e = esp_event_loop_create_default();   // Wi-Fi posts its events there
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { Serial.printf("[%s] event loop: %s\n", tag, esp_err_to_name(e)); return false; }
    event_loop = true;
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
  if ((e = esp_wifi_init(&cfg)) != ESP_OK) {
    Serial.printf("[%s] wifi init: %s, internal free %u\n", tag, esp_err_to_name(e), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    esp_wifi_deinit();   // what it did take
    return false;
  }
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  esp_wifi_set_mode(WIFI_MODE_STA);
  if ((e = esp_wifi_start()) != ESP_OK) {
    Serial.printf("[%s] wifi start: %s\n", tag, esp_err_to_name(e));
    esp_wifi_deinit();
    return false;
  }
  esp_wifi_set_ps(WIFI_PS_NONE);   // modem sleep would hold received packets until a beacon interval
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) {
    Serial.printf("[%s] esp_now_init failed\n", tag);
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
  up_flag() = true;
  uint8_t mac[6];
  esp_wifi_get_mac(WIFI_IF_STA, mac);
  Serial.printf("[%s] radio up, mac %02X:%02X:%02X:%02X:%02X:%02X, internal free %u (largest %u)\n", tag,
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  return true;
}

// Stops Wi-Fi and gives its RAM back.
inline void end(const char* tag) {
  if (!up_flag()) return;
  up_flag() = false;
  esp_now_deinit();
  esp_wifi_stop();
  esp_wifi_deinit();
  Serial.printf("[%s] radio down, internal free %u\n", tag, heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

// Unicast peer: the radio acknowledges and retries packets to it.
inline void add_peer(const uint8_t* mac) {
  esp_now_peer_info_t info{};
  memcpy(info.peer_addr, mac, 6);
  info.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&info);
}

inline void own_mac(uint8_t* mac) { esp_wifi_get_mac(WIFI_IF_STA, mac); }

}  // namespace radio
}  // namespace yomogame
