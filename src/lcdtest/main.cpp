// LCD DMA bring-up test (PlatformIO env "lcdtest", V2 board).
//
// What earlier runs showed: TFT_eSPI's own drawing works until spi_master
// touches SPI2; from then on nothing reaches the panel, not even a hardware
// reset + tft.init(). Two suspects:
//  - the panel's CS is tied low, so it frames bytes by counting clocks from
//    reset; a stray SCLK edge while spi_master sets the bus up shifts every
//    byte after it (cured by a panel reset *after* the bus is set up);
//  - spi_bus_free puts the pins back to plain GPIO, so TFT_eSPI's writes
//    stop reaching them (cured by never freeing the bus).
// So here the bus is set up once, never freed, and every test first clears
// SPI2's DMA_TX_ENA (left set by spi_master, which keeps TFT_eSPI's register
// writes from going out), hardware-resets and re-inits the panel through
// TFT_eSPI, shows "TEST n" (2s), then fills through spi_master only (4s):
//   TEST 1 green : commands and pixels from DMA buffers, SPI mode 3
//   TEST 2 blue  : commands as TXDATA, pixels from DMA buffers, mode 3
// and finally "END" through TFT_eSPI.
#include <Arduino.h>
#include <TFT_eSPI.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <soc/soc.h>

static TFT_eSPI tft;
static constexpr int W = 320, H = 240, ROWS = 8;
static uint16_t* buf[2];
static uint8_t* cmdbuf;
static spi_device_handle_t dev;

static uint16_t be(uint16_t c) { return (uint16_t)((c << 8) | (c >> 8)); }

static void fill_rows(uint16_t* out, int y0, int rows, int n, uint16_t color) {
  for (int r = 0; r < rows; r++) {
    int y = y0 + r;
    bool bar = false;
    for (int k = 0; k < n; k++) if (y >= 40 + k * 24 && y < 52 + k * 24) bar = true;
    uint16_t c = be(bar ? TFT_WHITE : color);
    for (int x = 0; x < W; x++) out[r * W + x] = c;
  }
}

static void panel_reinit(const char* label) {
  volatile uint32_t* dma_conf = (volatile uint32_t*)(DR_REG_SPI2_BASE + 0x30);
  *dma_conf &= ~((1u << 27) | (1u << 28));   // DMA_RX_ENA, DMA_TX_ENA
  tft.init();                                // TFT_RST pulse + init sequence
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(label, W / 2, H / 2, 4);
  Serial.println(label);
  delay(2000);
}

static void IRAM_ATTR pre_cb(spi_transaction_t* t) {
  gpio_set_level((gpio_num_t)TFT_DC, (int)(intptr_t)t->user);
}

static void send(const uint8_t* p, int n, int dc, bool via_dma) {
  spi_transaction_t t = {};
  t.length = 8 * n;
  t.user = (void*)(intptr_t)dc;
  if (via_dma) {
    memcpy(cmdbuf, p, n);
    t.tx_buffer = cmdbuf;
  } else {
    t.flags = SPI_TRANS_USE_TXDATA;
    memcpy(t.tx_data, p, n);
  }
  spi_device_polling_transmit(dev, &t);
}

static void spi_fill(int n, uint16_t color, bool cmd_dma) {
  uint8_t c = 0x2a, r = 0x2b, w = 0x2c;
  uint8_t cp[4] = {0, 0, (W - 1) >> 8, (W - 1) & 0xff};
  uint8_t rp[4] = {0, 0, (H - 1) >> 8, (H - 1) & 0xff};
  send(&c, 1, 0, cmd_dma); send(cp, 4, 1, cmd_dma);
  send(&r, 1, 0, cmd_dma); send(rp, 4, 1, cmd_dma);
  send(&w, 1, 0, cmd_dma);
  spi_transaction_t t[2] = {};
  int queued = 0, b = 0;
  for (int y = 0; y < H; y += ROWS) {
    if (queued == 2) {
      spi_transaction_t* done;
      spi_device_get_trans_result(dev, &done, portMAX_DELAY);
      queued--;
    }
    fill_rows(buf[b], y, ROWS, n, color);
    t[b] = spi_transaction_t{};
    t[b].length = W * ROWS * 16;
    t[b].tx_buffer = buf[b];
    t[b].user = (void*)1;
    spi_device_queue_trans(dev, &t[b], portMAX_DELAY);
    queued++;
    b ^= 1;
  }
  while (queued--) {
    spi_transaction_t* done;
    spi_device_get_trans_result(dev, &done, portMAX_DELAY);
  }
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  digitalWrite(TFT_BL, HIGH);
  for (int i = 0; i < 2; i++) buf[i] = (uint16_t*)heap_caps_malloc(W * ROWS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  cmdbuf = (uint8_t*)heap_caps_malloc(16, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);

  tft.init();
  spi_bus_config_t bus = {};
  bus.mosi_io_num = TFT_MOSI;
  bus.miso_io_num = -1;
  bus.sclk_io_num = TFT_SCLK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = W * ROWS * 2;
  esp_err_t e = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
  spi_device_interface_config_t d = {};
  d.clock_speed_hz = 40000000;
  d.mode = 3;
  d.spics_io_num = -1;
  d.queue_size = 2;
  d.flags = SPI_DEVICE_NO_DUMMY | SPI_DEVICE_HALFDUPLEX;
  d.pre_cb = pre_cb;
  esp_err_t e2 = spi_bus_add_device(SPI2_HOST, &d, &dev);
  Serial.printf("bus %d, device %d\n", (int)e, (int)e2);

  panel_reinit("TEST 1");
  spi_fill(1, TFT_GREEN, true);
  delay(4000);

  panel_reinit("TEST 2");
  spi_fill(2, TFT_BLUE, false);
  delay(4000);

  panel_reinit("END");
}

void loop() { delay(1000); }
