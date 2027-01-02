#pragma once

// The LCD through ESP-IDF's spi_master, with DMA, beside TFT_eSPI: for the
// emulators' frames (NES, GB, SNES), which go out in small DMA chunks while
// the next chunk is filled, instead of TFT_eSPI's CPU-fed pushes.
//
// Two things make that work on this board (src/lcdtest):
//  - the panel's CS is tied low, so it frames bytes by counting clocks from
//    reset; setting the bus up puts a stray edge on SCLK, so the panel is
//    reset and initialized again (TFT_eSPI's init) afterwards. The bus is
//    set up once and never freed (freeing it puts the pins back to plain
//    GPIO, and TFT_eSPI's writes stop reaching them);
//  - spi_master leaves SPI2's DMA_TX_ENA set, which keeps TFT_eSPI's
//    register-level writes from going out: release() clears it, after
//    which TFT_eSPI draws again (overlays, menus, the shell).

#include <Arduino.h>
#include <TFT_eSPI.h>
#include <driver/gpio.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <soc/soc.h>

#include "board.h"
#include "screen_area.h"

namespace yomogame {
namespace lcd_dma {

// pre-transfer callback (ISR): D/C from t->user, 0 = command, 1 = data.
// (A plain static function: IRAM_ATTR on an inline member trips the
// linker's literal placement.)
static void IRAM_ATTR pre_cb(spi_transaction_t* t) {
  gpio_set_level((gpio_num_t)TFT_DC, (int)(intptr_t)t->user);
}

static constexpr int kMaxTransfer = 320 * 16 * 2;   // bytes in one transaction

struct State {
  spi_device_handle_t dev = nullptr;
  uint8_t* cmd = nullptr;   // command bytes (DMA-capable)
  int queued = 0;
};
inline State& st() { static State s; return s; }

// TFT_eSPI's writes go out again (after frames sent here).
inline void release() {
  volatile uint32_t* dma_conf = (volatile uint32_t*)(DR_REG_SPI2_BASE + 0x30);
  *dma_conf &= ~((1u << 27) | (1u << 28));   // DMA_RX_ENA, DMA_TX_ENA
}

// Sets the bus up (the first time: the panel is initialized again and
// cleared, and the viewport is the screen area's), or only releases it.
inline bool begin(TFT_eSPI& s) {
  State& g = st();
  if (g.dev) { release(); return true; }
  if (!g.cmd) g.cmd = (uint8_t*)heap_caps_malloc(16, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  if (!g.cmd) return false;
  spi_bus_config_t bus = {};
  bus.mosi_io_num = TFT_MOSI;
  bus.miso_io_num = -1;
  bus.sclk_io_num = TFT_SCLK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = kMaxTransfer;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
  spi_device_interface_config_t dev = {};
  dev.clock_speed_hz = SPI_FREQUENCY;   // as TFT_eSPI: 80MHz
  dev.mode = 3;                         // as TFT_eSPI for an ST7789 without CS
  dev.spics_io_num = -1;
  dev.queue_size = 2;
  dev.flags = SPI_DEVICE_NO_DUMMY | SPI_DEVICE_HALFDUPLEX;
  dev.pre_cb = pre_cb;
  if (spi_bus_add_device(SPI2_HOST, &dev, &g.dev) != ESP_OK) return false;
  release();
  s.init();
  s.setRotation(1);
  s.fillScreen(TFT_BLACK);
  screen_area::use(s);
  return true;
}

inline spi_device_handle_t device() { return st().dev; }

// A few bytes (a command or its parameters), waited for.
inline void send(const uint8_t* p, int n, int dc) {
  State& g = st();
  spi_transaction_t t = {};
  memcpy(g.cmd, p, n);
  t.length = 8 * n;
  t.tx_buffer = g.cmd;
  t.user = (void*)(intptr_t)dc;
  spi_device_polling_transmit(g.dev, &t);
}

// The rectangle the pixels that follow fill; x in the screen area (board.h:
// the panel's columns from SCREEN_X0). No transfers may be queued.
inline void window(int x0, int y0, int x1, int y1) {
  x0 += SCREEN_X0;
  x1 += SCREEN_X0;
  uint8_t caset = 0x2a, raset = 0x2b, ramwr = 0x2c;
  uint8_t c[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t r[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  send(&caset, 1, 0); send(c, 4, 1);
  send(&raset, 1, 0); send(r, 4, 1);
  send(&ramwr, 1, 0);
}

// Pixels (big-endian RGB565, DMA-capable memory, at most kMaxTransfer
// bytes) queued behind those already queued; *t must stay untouched until
// wait() has returned it. At most two are queued at once: with two
// queued, wait for one first.
inline void queue(spi_transaction_t* t, const void* px, int bytes) {
  State& g = st();
  *t = spi_transaction_t{};
  t->length = bytes * 8;
  t->tx_buffer = px;
  t->user = (void*)1;
  spi_device_queue_trans(g.dev, t, portMAX_DELAY);
  g.queued++;
}

inline int queued() { return st().queued; }

// The oldest queued transfer, once sent.
inline void wait() {
  State& g = st();
  if (!g.queued) return;
  spi_transaction_t* done;
  spi_device_get_trans_result(g.dev, &done, portMAX_DELAY);
  g.queued--;
}

inline void wait_all() { while (st().queued) wait(); }

}  // namespace lcd_dma
}  // namespace yomogame
