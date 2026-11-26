
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "ppu.h"
#include "snes.h"
#include "statehandler.h"
#include "snes_prof.h"
#include "snes_alloc.h"
#include <stddef.h>

// array for layer definitions per mode:
//   0-7: mode 0-7; 8: mode 1 + l3prio; 9: mode 7 + extbg

//   0-3; layers 1-4; 4: sprites; 5: nonexistent
static const int layersPerMode[10][12] = {
  {4, 0, 1, 4, 0, 1, 4, 2, 3, 4, 2, 3},
  {4, 0, 1, 4, 0, 1, 4, 2, 4, 2, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 4, 0, 4, 5, 5, 5, 5, 5, 5},
  {4, 4, 4, 0, 4, 5, 5, 5, 5, 5, 5, 5},
  {2, 4, 0, 1, 4, 0, 1, 4, 4, 2, 5, 5},
  {4, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5, 5}
};

static const int prioritysPerMode[10][12] = {
  {3, 1, 1, 2, 0, 0, 1, 1, 1, 0, 0, 0},
  {3, 1, 1, 2, 0, 0, 1, 1, 0, 0, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 0, 0, 5, 5, 5, 5, 5, 5},
  {3, 2, 1, 0, 0, 5, 5, 5, 5, 5, 5, 5},
  {1, 3, 1, 1, 2, 0, 0, 1, 0, 0, 5, 5},
  {3, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5, 5}
};

static const int layerCountPerMode[10] = {
  12, 10, 8, 8, 8, 8, 6, 5, 10, 7
};

static const int bitDepthsPerMode[10][4] = {
  {2, 2, 2, 2},
  {4, 4, 2, 5},
  {4, 4, 5, 5},
  {8, 4, 5, 5},
  {8, 2, 5, 5},
  {4, 2, 5, 5},
  {4, 5, 5, 5},
  {8, 5, 5, 5},
  {4, 4, 2, 5},
  {8, 7, 5, 5}
};

static const int spriteSizes[8][2] = {
  {8, 16}, {8, 32}, {8, 64}, {16, 32},
  {16, 64}, {32, 64}, {16, 32}, {16, 32}
};

static uint16_t ppu_getOffsetValue(Ppu* ppu, int col, int row);
static int ppu_bgFetch(Ppu* ppu, int x, int y, int layer, int* prio);
static void ppu_handleOPT(Ppu* ppu, int layer, int* lx, int* ly);
static void ppu_calculateMode7Starts(Ppu* ppu, int y);
static int ppu_getPixelForMode7(Ppu* ppu, int x, int layer, bool priority);
static bool ppu_getWindowState(Ppu* ppu, int layer, int x);
static void ppu_evaluateSprites(Ppu* ppu, int line);
static uint16_t ppu_getVramRemap(Ppu* ppu);

static void ppu_asyncSync(Ppu* ppu);
static void ppu_asyncGuardFlush(Ppu* ppu);
typedef struct RenderScratch RenderScratch;
static RenderScratch* g_rs;
static void ppu_scratchAlloc(void);
static void ppu_asyncBeforeClear(Ppu* ppu);
static void ppu_asyncPushWrite(Ppu* ppu, int type, int index, uint16_t value);

Ppu* ppu_init(Snes* snes) {
  // SLOW: next to WRAM and ARAM there is no internal RAM left for VRAM on
  // the device, and the line renderer (the main VRAM reader) works on its
  // own copy anyway when it runs on the other core (ppu_asyncEnable)
  Ppu* ppu = SNES_ALLOC_SLOW(sizeof(Ppu));
  ppu->snes = snes;
  ppu_scratchAlloc();
  ppu->async = NULL;
  for(int i = 0; i < 2; i++) ppu->field[i] = SNES_ALLOC_SLOW(256 * 239 * sizeof(uint16_t));
  return ppu;
}

void ppu_free(Ppu* ppu) {
  free(ppu->field[0]);
  free(ppu->field[1]);
  free(ppu);
}

void ppu_reset(Ppu* ppu) {
  memset(ppu->vram, 0, sizeof(ppu->vram));
  ppu->vramPointer = 0;
  ppu->vramIncrementOnHigh = false;
  ppu->vramIncrement = 1;
  ppu->vramRemapMode = 0;
  ppu->vramReadBuffer = 0;
  memset(ppu->cgram, 0, sizeof(ppu->cgram));
  ppu->palDirty = true;
  ppu->cgramPointer = 0;
  ppu->cgramSecondWrite = false;
  ppu->cgramBuffer = 0;
  memset(ppu->oam, 0, sizeof(ppu->oam));
  memset(ppu->highOam, 0, sizeof(ppu->highOam));
  ppu->oamAdr = 0;
  ppu->oamAdrWritten = 0;
  ppu->oamInHigh = false;
  ppu->oamInHighWritten = false;
  ppu->oamSecondWrite = false;
  ppu->oamBuffer = 0;
  ppu->objPriority = false;
  ppu->objTileAdr1 = 0;
  ppu->objTileAdr2 = 0;
  ppu->objSize = 0;
  memset(ppu->objPixelBuffer, 0, sizeof(ppu->objPixelBuffer));
  memset(ppu->objPriorityBuffer, 0, sizeof(ppu->objPriorityBuffer));
  ppu->timeOver = false;
  ppu->rangeOver = false;
  ppu->objInterlace = false;
  ppu->objCacheDirty = true;
  for(int i = 0; i < 4; i++) {
    ppu->bgLayer[i].hScroll = 0;
    ppu->bgLayer[i].vScroll = 0;
    ppu->bgLayer[i].tilemapWider = false;
    ppu->bgLayer[i].tilemapHigher = false;
    ppu->bgLayer[i].tilemapAdr = 0;
    ppu->bgLayer[i].tileAdr = 0;
    ppu->bgLayer[i].bigTiles = false;
    ppu->bgLayer[i].mosaicEnabled = false;
  }
  ppu->scrollPrev = 0;
  ppu->scrollPrev2 = 0;
  ppu->mosaicSize = 1;
  ppu->mosaicStartLine = 1;
  for(int i = 0; i < 5; i++) {
    ppu->layer[i].mainScreenEnabled = false;
    ppu->layer[i].subScreenEnabled = false;
    ppu->layer[i].mainScreenWindowed = false;
    ppu->layer[i].subScreenWindowed = false;
  }
  memset(ppu->m7matrix, 0, sizeof(ppu->m7matrix));
  ppu->m7prev = 0;
  ppu->m7largeField = false;
  ppu->m7charFill = false;
  ppu->m7xFlip = false;
  ppu->m7yFlip = false;
  ppu->m7extBg = false;
  ppu->m7startX = 0;
  ppu->m7startY = 0;
  for(int i = 0; i < 6; i++) {
    ppu->windowLayer[i].window1enabled = false;
    ppu->windowLayer[i].window2enabled = false;
    ppu->windowLayer[i].window1inversed = false;
    ppu->windowLayer[i].window2inversed = false;
    ppu->windowLayer[i].maskLogic = 0;
  }
  ppu->window1left = 0;
  ppu->window1right = 0;
  ppu->window2left = 0;
  ppu->window2right = 0;
  ppu->clipMode = 0;
  ppu->preventMathMode = 0;
  ppu->addSubscreen = false;
  ppu->subtractColor = false;
  ppu->halfColor = false;
  memset(ppu->mathEnabled, 0, sizeof(ppu->mathEnabled));
  ppu->fixedColorR = 0;
  ppu->fixedColorG = 0;
  ppu->fixedColorB = 0;
  ppu->forcedBlank = true;
  ppu->brightness = 0;
  ppu->mode = 0;
  ppu->bg3priority = false;
  ppu->evenFrame = false;
  ppu->pseudoHires = false;
  ppu->overscan = false;
  ppu->frameOverscan = false;
  ppu->interlace = false;
  ppu->frameInterlace = false;
  ppu->directColor = false;
  ppu->hCount = 0;
  ppu->vCount = 0;
  ppu->hCountSecond = false;
  ppu->vCountSecond = false;
  ppu->countersLatched = false;
  ppu->ppu1openBus = 0;
  ppu->ppu2openBus = 0;
  if(ppu->async) ppu_asyncBeforeClear(ppu);
  for(int i = 0; i < 2; i++) memset(ppu->field[i], 0, 256 * 239 * sizeof(uint16_t));
  if(ppu->async) ppu_asyncSync(ppu);
}

void ppu_handleState(Ppu* ppu, StateHandler* sh) {
  sh_handleBools(sh,
    &ppu->vramIncrementOnHigh, &ppu->cgramSecondWrite, &ppu->oamInHigh, &ppu->oamInHighWritten, &ppu->oamSecondWrite,
    &ppu->objPriority, &ppu->timeOver, &ppu->rangeOver, &ppu->objInterlace, &ppu->m7largeField, &ppu->m7charFill,
    &ppu->m7xFlip, &ppu->m7yFlip, &ppu->m7extBg, &ppu->addSubscreen, &ppu->subtractColor, &ppu->halfColor,
    &ppu->mathEnabled[0], &ppu->mathEnabled[1], &ppu->mathEnabled[2], &ppu->mathEnabled[3], &ppu->mathEnabled[4],
    &ppu->mathEnabled[5], &ppu->forcedBlank, &ppu->bg3priority, &ppu->evenFrame, &ppu->pseudoHires, &ppu->overscan,
    &ppu->frameOverscan, &ppu->interlace, &ppu->frameInterlace, &ppu->directColor, &ppu->hCountSecond, &ppu->vCountSecond,
    &ppu->countersLatched, NULL
  );
  sh_handleBytes(sh,
    &ppu->vramRemapMode, &ppu->cgramPointer, &ppu->cgramBuffer, &ppu->oamAdr, &ppu->oamAdrWritten, &ppu->oamBuffer,
    &ppu->objSize, &ppu->scrollPrev, &ppu->scrollPrev2, &ppu->mosaicSize, &ppu->mosaicStartLine, &ppu->m7prev,
    &ppu->window1left, &ppu->window1right, &ppu->window2left, &ppu->window2right, &ppu->clipMode, &ppu->preventMathMode,
    &ppu->fixedColorR, &ppu->fixedColorG, &ppu->fixedColorB, &ppu->brightness, &ppu->mode,
    &ppu->ppu1openBus, &ppu->ppu2openBus, NULL
  );
  sh_handleWords(sh,
    &ppu->vramPointer, &ppu->vramIncrement, &ppu->vramReadBuffer, &ppu->objTileAdr1, &ppu->objTileAdr2,
    &ppu->hCount, &ppu->vCount, NULL
  );
  sh_handleWordsS(sh,
    &ppu->m7matrix[0], &ppu->m7matrix[1], &ppu->m7matrix[2], &ppu->m7matrix[3], &ppu->m7matrix[4], &ppu->m7matrix[5],
    &ppu->m7matrix[6], &ppu->m7matrix[7], NULL
  );
  sh_handleIntsS(sh, &ppu->m7startX, &ppu->m7startY, NULL);
  for(int i = 0; i < 4; i++) {
    sh_handleBools(sh,
      &ppu->bgLayer[i].tilemapWider, &ppu->bgLayer[i].tilemapHigher, &ppu->bgLayer[i].bigTiles,
      &ppu->bgLayer[i].mosaicEnabled, NULL
    );
    sh_handleWords(sh,
      &ppu->bgLayer[i].hScroll, &ppu->bgLayer[i].vScroll, &ppu->bgLayer[i].tilemapAdr, &ppu->bgLayer[i].tileAdr, NULL
    );
  }
  for(int i = 0; i < 5; i++) {
    sh_handleBools(sh,
      &ppu->layer[i].mainScreenEnabled, &ppu->layer[i].subScreenEnabled, &ppu->layer[i].mainScreenWindowed,
      &ppu->layer[i].subScreenWindowed, NULL
    );
  }
  for(int i = 0; i < 6; i++) {
    sh_handleBools(sh,
      &ppu->windowLayer[i].window1enabled, &ppu->windowLayer[i].window1inversed, &ppu->windowLayer[i].window2enabled,
      &ppu->windowLayer[i].window2inversed, NULL
    );
    sh_handleBytes(sh, &ppu->windowLayer[i].maskLogic, NULL);
  }
  sh_handleWordArray(sh, ppu->vram, 0x8000);
  sh_handleWordArray(sh, ppu->cgram, 0x100);
  ppu->palDirty = true;
  sh_handleWordArray(sh, ppu->oam, 0x100);
  sh_handleByteArray(sh, ppu->highOam, 0x20);
  ppu->objCacheDirty = true;
  sh_handleByteArray(sh, ppu->objPixelBuffer, 256);
  sh_handleByteArray(sh, ppu->objPriorityBuffer, 256);
  if(!sh->saving && ppu->async) ppu_asyncSync(ppu);
}

bool ppu_checkOverscan(Ppu* ppu) {
  // called at (0,225)
  ppu->frameOverscan = ppu->overscan; // set if we have a overscan-frame
  return ppu->frameOverscan;
}

void ppu_handleVblank(Ppu* ppu) {
  // called either right after ppu_checkOverscan at (0,225), or at (0,240)
  if(!ppu->forcedBlank) {
    ppu->oamAdr = ppu->oamAdrWritten;
    ppu->oamInHigh = ppu->oamInHighWritten;
    ppu->oamSecondWrite = false;
  }
  ppu->frameInterlace = ppu->interlace; // set if we have a interlaced frame
}

void ppu_handleFrameStart(Ppu* ppu) {
  // called at (0, 0)
  ppu->skipLines = ppu->skipNext;
  ppu->mosaicStartLine = 1;
  ppu->rangeOver = false;
  ppu->timeOver = false;
  ppu->evenFrame = !ppu->evenFrame;
}

// ---------------------------------------------------------------------------
// Line renderer (yomogame). Produces exactly what LakeSnes' per-pixel
// ppu_handlePixel/ppu_getPixel did for the main screen, but a line at a time:
//   1. each BG layer is fetched once per line into bgLine (tile by tile
//      for the common modes; per pixel for OPT / hires / mode 7),
//   2. window masks are built once per line per layer,
//   3. main and sub screens are composed one layer at a time into keys
//      (rank, layer, pixel), keeping per pixel the entry that comes first
//      in the mode's layer/priority list (= the first match of the original
//      front-to-back search),
//   4. color math and brightness run per pixel, straight to RGB565 (lines
//      without math through a cached CGRAM -> RGB565 palette).
// ---------------------------------------------------------------------------

// BG line entries: bits 0-10 the pixel (0 = transparent), bit 12 the tile's
// priority, bit 13 "matches any priority" (mode 7 BG1).
#define BGE_PIXEL 0x7ff
#define BGE_PRIO 0x1000
#define BGE_ANY 0x2000

// Per-line scratch, shared by the single PPU instance.
// bgLine[variant][layer]: x = 0-255 at index BG_PAD + x; the pads let whole
// 8-pixel strips be written at any scroll offset. variant 1 is the sub
// screen in modes 5/6 (the only case where main and sub sample differently).
#define BG_PAD 8
// composed [main/sub] screen: rank << 16 | layer << 12 | pixel, smallest wins
#define KEY_NONE 0xffffffffu
#define KEY_BACKDROP ((0xffu << 16) | (5u << 12))

// The renderer's tables and per-line scratch (~13KB), allocated on first
// use (SNES_ALLOC_FAST) rather than static, so it takes internal RAM only
// when an SNES game runs. Used by one thread: the one rendering lines.
struct RenderScratch {
  uint16_t bgLine[2][4][BG_PAD + 256 + BG_PAD];
  bool bgDone[2][4];
  uint8_t winMask[6][256] __attribute__((aligned(4)));   // window state per layer (5 = color window)
  uint8_t winIn[2][256] __attribute__((aligned(4)));     // inside window 1 / 2 (0 or 1)
  bool winUsed[6];
  uint32_t scrKey[2][256];
  uint8_t lut5[16][32];
  uint8_t lut6[16][32];
  uint32_t planeTab[2][256];
  uint16_t pal565[256];
  uint32_t pal10[256];
  uint32_t palDirtyBits[8];   // CGRAM entries changed since pal565/pal10 were built
  uint8_t rankTab[10][5][4];
};
#define bgLine (g_rs->bgLine)
#define bgDone (g_rs->bgDone)
#define winMask (g_rs->winMask)
#define palDirtyBits (g_rs->palDirtyBits)
#define winIn (g_rs->winIn)
#define winUsed (g_rs->winUsed)
#define scrKey (g_rs->scrKey)
#define lut5 (g_rs->lut5)
#define lut6 (g_rs->lut6)
#define planeTab (g_rs->planeTab)
#define pal565 (g_rs->pal565)
#define pal10 (g_rs->pal10)
#define rankTab (g_rs->rankTab)


// brightness (0-15) x 5-bit component -> RGB565 field, as LakeSnes'
// ((c << 3) | (c >> 2)) * brightness / 15 truncated to 5 or 6 bits.
// planeTab[hFlip][byte]: the byte's 8 bits spread to bit 0 of 8 nibbles,
// nibble n = screen pixel n of a tile row (bit 7 first unless h-flipped).
static bool lutReady;

// CGRAM as RGB565 at palBrightness; rebuilt when ppu->palDirty is set
// (CGRAM written, state loaded, reset) or the brightness changes.
static int palBrightness = -1;
// CGRAM unpacked to r | g << 10 | b << 20 (color math works on all three
// channels at once in these 10-bit fields), built alongside pal565.
#define F10_LOW5 0x01f07c1fu   // bits 0-4 of each field
#define F10_BIT5 0x02008020u   // bit 5 of each field
#define F10_32 F10_BIT5        // 32 in each field

static inline uint32_t ppu_pack10(int r, int g, int b) {
  return (uint32_t) r | ((uint32_t) g << 10) | ((uint32_t) b << 20);
}

static void ppu_scratchAlloc(void) {
  if(!g_rs) g_rs = SNES_ALLOC_FAST(sizeof(RenderScratch));
}

static void ppu_initLuts(void) {
  ppu_scratchAlloc();
  for(int b = 0; b < 16; b++) {
    for(int c = 0; c < 32; c++) {
      int v = ((c << 3) | (c >> 2)) * b / 15;
      lut5[b][c] = v >> 3;
      lut6[b][c] = v >> 2;
    }
  }
  for(int v = 0; v < 256; v++) {
    uint32_t n = 0, f = 0;
    for(int px = 0; px < 8; px++) {
      n |= (uint32_t) ((v >> (7 - px)) & 1) << (px * 4);
      f |= (uint32_t) ((v >> px) & 1) << (px * 4);
    }
    planeTab[0][v] = n;
    planeTab[1][v] = f;
  }
  lutReady = true;
}

static inline void ppu_palEntry(Ppu* ppu, const uint8_t* l5, const uint8_t* l6, int i) {
  uint16_t c = ppu->cgram[i];
  pal565[i] = (l5[c & 0x1f] << 11) | (l6[(c >> 5) & 0x1f] << 5) | l5[(c >> 10) & 0x1f];
  pal10[i] = ppu_pack10(c & 0x1f, (c >> 5) & 0x1f, (c >> 10) & 0x1f);
}

// Brings pal565/pal10 up to date: everything after a brightness change,
// reset or state load (ppu->palDirty), else just the CGRAM entries written
// since (palDirtyBits; games that rewrite colors every line via HDMA would
// otherwise rebuild all 256 each line).
static void ppu_updatePalette(Ppu* ppu) {
  int bri = ppu->brightness & 15;
  const uint8_t* l5 = lut5[bri];
  const uint8_t* l6 = lut6[bri];
  if(ppu->palDirty || bri != palBrightness) {
    for(int i = 0; i < 256; i++) ppu_palEntry(ppu, l5, l6, i);
    memset(palDirtyBits, 0, sizeof(palDirtyBits));
    palBrightness = bri;
    ppu->palDirty = false;
    return;
  }
  for(int w = 0; w < 8; w++) {
    uint32_t bits = palDirtyBits[w];
    while(bits) {
      ppu_palEntry(ppu, l5, l6, w * 32 + __builtin_ctz(bits));
      bits &= bits - 1;
    }
    palDirtyBits[w] = 0;
  }
}

static inline void ppu_markPal(int i) { palDirtyBits[i >> 5] |= 1u << (i & 31); }

// rank[actMode][layer][prio]: position of (layer, prio) in the mode's
// front-to-back list (0 = frontmost), 0xff if absent. prio is 0/1 for BG
// (2 = any, for mode 7 BG1), 0-3 for OBJ (layer 4). The first match of the
// original search is the entry with the lowest rank.
static bool rankReady;

static void ppu_initRanks(void) {
  ppu_scratchAlloc();
  memset(rankTab, 0xff, sizeof(rankTab));
  for(int m = 0; m < 10; m++) {
    for(int i = layerCountPerMode[m] - 1; i >= 0; i--) {
      int l = layersPerMode[m][i], p = prioritysPerMode[m][i];
      rankTab[m][l][p] = i;
      if(l < 4) rankTab[m][l][2] = i;   // frontmost entry of this BG, any priority
    }
  }
  rankReady = true;
}

// Window masks for line, as ppu_getWindowState per pixel but a word (4
// pixels) at a time: each window's inside span once, then per layer the
// inversions and the mask logic.
SNES_HOT static void ppu_buildWindows(Ppu* ppu) {
  SNES_PROF_IN(SNES_PROF_WIN);
  bool need1 = false, need2 = false;
  for(int l = 0; l < 6; l++) {
    WindowLayer* w = &ppu->windowLayer[l];
    winUsed[l] = w->window1enabled || w->window2enabled;
    need1 |= w->window1enabled;
    need2 |= w->window2enabled;
  }
  if(need1) {
    memset(winIn[0], 0, 256);
    if(ppu->window1left <= ppu->window1right) memset(winIn[0] + ppu->window1left, 1, ppu->window1right - ppu->window1left + 1);
  }
  if(need2) {
    memset(winIn[1], 0, 256);
    if(ppu->window2left <= ppu->window2right) memset(winIn[1] + ppu->window2left, 1, ppu->window2right - ppu->window2left + 1);
  }
  const uint32_t* in1 = (const uint32_t*) winIn[0];
  const uint32_t* in2 = (const uint32_t*) winIn[1];
  for(int l = 0; l < 6; l++) {
    if(!winUsed[l]) continue;
    WindowLayer* w = &ppu->windowLayer[l];
    uint32_t* out = (uint32_t*) winMask[l];
    uint32_t i1 = w->window1inversed ? 0x01010101u : 0, i2 = w->window2inversed ? 0x01010101u : 0;
    if(!w->window2enabled) {
      for(int k = 0; k < 64; k++) out[k] = in1[k] ^ i1;
    } else if(!w->window1enabled) {
      for(int k = 0; k < 64; k++) out[k] = in2[k] ^ i2;
    } else {
      switch(w->maskLogic) {
        case 0: for(int k = 0; k < 64; k++) out[k] = (in1[k] ^ i1) | (in2[k] ^ i2); break;
        case 1: for(int k = 0; k < 64; k++) out[k] = (in1[k] ^ i1) & (in2[k] ^ i2); break;
        case 2: for(int k = 0; k < 64; k++) out[k] = (in1[k] ^ i1) ^ (in2[k] ^ i2); break;
        default: for(int k = 0; k < 64; k++) out[k] = (in1[k] ^ i1) ^ (in2[k] ^ i2) ^ 0x01010101u; break;
      }
    }
  }
  SNES_PROF_OUT();
}

// One 8-pixel strip of a non-hires, non-OPT BG layer at tilemap position
// (lx, ly) (both already & 0x3ff, lx at a strip start), decoded: pixel n
// (screen order) is nibble n of lo, plus nibble n of hi << 4 for 8bpp; a
// non-zero pixel's entry is base + pixel (base holds the priority bit).
typedef struct { uint32_t lo, hi; uint32_t base; } BgStrip;

static SNES_INLINE_ANY BgStrip ppu_bgDecode(Ppu* ppu, int layer, int lx, int ly) {
  BgLayer* bg = &ppu->bgLayer[layer];
  int tileBits = bg->bigTiles ? 4 : 3;
  int tileHighBit = bg->bigTiles ? 0x200 : 0x100;
  uint16_t tilemapAdr = bg->tilemapAdr + (((ly >> tileBits) & 0x1f) << 5 | ((lx >> tileBits) & 0x1f));
  if((lx & tileHighBit) && bg->tilemapWider) tilemapAdr += 0x400;
  if((ly & tileHighBit) && bg->tilemapHigher) tilemapAdr += bg->tilemapWider ? 0x800 : 0x400;
  uint16_t tile = ppu->vram[tilemapAdr & 0x7fff];
  uint16_t prioBit = (tile & 0x2000) ? BGE_PRIO : 0;
  int paletteNum = (tile & 0x1c00) >> 10;
  int row = (tile & 0x8000) ? 7 - (ly & 0x7) : (ly & 0x7);
  bool hFlip = tile & 0x4000;
  int tileNum = tile & 0x3ff;
  if(bg->bigTiles) {
    if(((bool) (lx & 8)) ^ hFlip) tileNum += 1;
    if(((bool) (ly & 8)) ^ ((bool) (tile & 0x8000))) tileNum += 0x10;
  }
  int bitDepth = bitDepthsPerMode[ppu->mode][layer];
  if(ppu->mode == 0) paletteNum += 8 * layer;
  int base = bg->tileAdr + ((tileNum & 0x3ff) * 4 * bitDepth) + row;
  BgStrip st;
  st.base = ((bitDepth > 4 ? 256 : bitDepth > 2 ? 16 : 4) * paletteNum) | prioBit;
  // planar -> chunky: 8 pixels x 4 bits in one word per 4 bit planes
  const uint32_t* t = planeTab[hFlip];
  uint16_t pl1 = ppu->vram[base & 0x7fff];
  st.lo = t[pl1 & 0xff] | (t[pl1 >> 8] << 1);
  st.hi = 0;
  if(bitDepth > 2) {
    uint16_t pl2 = ppu->vram[(base + 8) & 0x7fff];
    st.lo |= (t[pl2 & 0xff] << 2) | (t[pl2 >> 8] << 3);
  }
  if(bitDepth > 4) {
    uint16_t pl3 = ppu->vram[(base + 16) & 0x7fff];
    uint16_t pl4 = ppu->vram[(base + 24) & 0x7fff];
    st.hi = t[pl3 & 0xff] | (t[pl3 >> 8] << 1) | (t[pl4 & 0xff] << 2) | (t[pl4 >> 8] << 3);
  }
  return st;
}

// ppu_bgDecode written out as line entries for screen pixels 0-7 of the strip.
SNES_HOT static void ppu_bgStrip(Ppu* ppu, int layer, int lx, int ly, uint16_t* out) {
  BgStrip st = ppu_bgDecode(ppu, layer, lx, ly);
  if((st.lo | st.hi) == 0) {
    memset(out, 0, 8 * sizeof(uint16_t));
    return;
  }
  #pragma GCC unroll 8
  for(int px = 0; px < 8; px++) {
    int pixel = ((st.lo >> (px * 4)) & 0xf) | (((st.hi >> (px * 4)) & 0xf) << 4);
    out[px] = pixel == 0 ? 0 : st.base + pixel;
  }
}

// Fills bgLine[variant][layer] for line y.
SNES_HOT static void ppu_renderBgLine(Ppu* ppu, int y, int layer, int variant) {
  SNES_PROF_IN(SNES_PROF_BG);
  uint16_t* out = bgLine[variant][layer] + BG_PAD;
  BgLayer* bg = &ppu->bgLayer[layer];
  bool mosaic = bg->mosaicEnabled && ppu->mosaicSize > 1;
  int mode = ppu->mode;
  if(mode == 7) {
    for(int x = 0; x < 256; x++) {
      int lx = mosaic ? x - x % ppu->mosaicSize : x;
      int raw = ppu_getPixelForMode7(ppu, lx, 0, false);   // layer 0: the raw pixel
      if(layer == 1) {
        // EXTBG: bit 7 is the priority
        out[x] = (raw & 0x7f) ? (raw & 0x7f) | ((raw & 0x80) ? BGE_PRIO : 0) : 0;
      } else {
        out[x] = raw ? raw | BGE_ANY : 0;
      }
    }
    SNES_PROF_OUT();
    return;
  }
  int ly = y;
  if(mosaic) ly -= (ly - ppu->mosaicStartLine) % ppu->mosaicSize;
  bool hires = mode == 5 || mode == 6;
  bool opt = mode == 2 || mode == 4 || mode == 6;
  if(!hires && !opt) {
    int sy = (ly + bg->vScroll) & 0x3ff;
    int lx = bg->hScroll & 0x3ff;
    int off = lx & 7;
    lx &= ~7;
    for(int x = -off; x < 256; x += 8) {
      ppu_bgStrip(ppu, layer, lx, sy, out + x);
      lx = (lx + 8) & 0x3ff;
    }
    if(mosaic) {
      for(int x = 0; x < 256; x++) out[x] = out[x - x % ppu->mosaicSize];
    }
    SNES_PROF_OUT();
    return;
  }
  // general path: the original per-pixel coordinate transform
  for(int x = 0; x < 256; x++) {
    int lx = x, yy = y;
    if(mosaic) {
      lx -= lx % ppu->mosaicSize;
      yy -= (yy - ppu->mosaicStartLine) % ppu->mosaicSize;
    }
    lx += bg->hScroll;
    if(hires) {
      lx *= 2;
      lx += (variant == 1 || bg->mosaicEnabled) ? 0 : 1;
      if(ppu->interlace) {
        yy *= 2;
        yy += (ppu->evenFrame || bg->mosaicEnabled) ? 0 : 1;
      }
    }
    yy += bg->vScroll;
    if(opt) ppu_handleOPT(ppu, layer, &lx, &yy);
    int p;
    int v = ppu_bgFetch(ppu, lx & 0x3ff, yy & 0x3ff, layer, &p);
    out[x] = v ? v | (p ? BGE_PRIO : 0) : 0;
  }
  SNES_PROF_OUT();
}

// Folds one line of BG entries into a screen's keys (smallest key wins).
// Transparent pixels are skipped and keys only stored when they win: on the
// device, stores cost more than the branches.
SNES_HOT static void ppu_applyBgLine(uint32_t* key, const uint8_t* mask, const uint16_t* line, const uint32_t* kb) {
  // entry bits 12-13 -> priority index 0 (prio 0), 1 (prio 1), 2/3 (any)
  uint32_t kbe[4] = {kb[0], kb[1], kb[2], kb[2]};
  if(mask) {
    for(int x = 0; x < 256; x++) {
      uint32_t e = line[x];
      if(!(e & BGE_PIXEL) || mask[x]) continue;
      uint32_t k = kbe[e >> 12] | (e & BGE_PIXEL);
      if(k < key[x]) key[x] = k;
    }
  } else {
    for(int x = 0; x < 256; x++) {
      uint32_t e = line[x];
      if(!(e & BGE_PIXEL)) continue;
      uint32_t k = kbe[e >> 12] | (e & BGE_PIXEL);
      if(k < key[x]) key[x] = k;
    }
  }
}

SNES_HOT static void ppu_applyObj(Ppu* ppu, uint32_t* key, const uint8_t* mask, const uint32_t* kb) {
  const uint8_t* pix = ppu->objPixelBuffer;
  const uint8_t* prio = ppu->objPriorityBuffer;
  for(int x = 0; x < 256; x++) {
    if(!pix[x] || (mask && mask[x])) continue;
    uint32_t k = kb[prio[x] & 3] | pix[x];
    if(k < key[x]) key[x] = k;
  }
}

// BG layer straight into the keys of the screens it is on (keyS NULL if
// not on the sub screen, keyM likewise), strip by strip, skipping fully
// transparent strips. Only for the plain case: no mosaic, hires, OPT or
// mode 7 (then ppu_renderBgLine + ppu_applyBgLine).
// The strip loop of ppu_fusedBg, for the screens/masks given; inlined with
// constant flags so the common cases (main only or main + sub, no windows)
// get loops without the per-pixel tests.
static SNES_INLINE_ANY void ppu_fusedStrips(Ppu* ppu, int layer, int sy, int lx, int off, const uint32_t* kb,
                                            uint32_t* keyM, const uint8_t* maskM, uint32_t* keyS, const uint8_t* maskS,
                                            const bool M, const bool MM, const bool S, const bool SM) {
  for(int x = -off; x < 256; x += 8, lx = (lx + 8) & 0x3ff) {
    BgStrip st = ppu_bgDecode(ppu, layer, lx, sy);
    if((st.lo | st.hi) == 0) continue;
    uint32_t kbase = kb[(st.base & BGE_PRIO) ? 1 : 0];
    if(kbase == KEY_NONE) continue;
    uint32_t kv = kbase | (st.base & BGE_PIXEL);   // + pixel: no carry out of the pixel bits
    int p0 = x < 0 ? -x : 0, p1 = x > 248 ? 256 - x : 8;
    for(int px = p0; px < p1; px++) {
      uint32_t pixel = ((st.lo >> (px * 4)) & 0xf) | (((st.hi >> (px * 4)) & 0xf) << 4);
      if(!pixel) continue;
      uint32_t k = kv + pixel;
      int X = x + px;
      if(M && !(MM && maskM[X]) && k < keyM[X]) keyM[X] = k;
      if(S && !(SM && maskS[X]) && k < keyS[X]) keyS[X] = k;
    }
  }
}

SNES_HOT static void ppu_fusedBg(Ppu* ppu, int y, int layer, const uint32_t* kb,
                                 uint32_t* keyM, const uint8_t* maskM, uint32_t* keyS, const uint8_t* maskS) {
  SNES_PROF_IN(SNES_PROF_BG);
  BgLayer* bg = &ppu->bgLayer[layer];
  int sy = (y + bg->vScroll) & 0x3ff;
  int lx = bg->hScroll & 0x3ff;
  int off = lx & 7;
  lx &= ~7;
  if(keyM && !maskM && !keyS) {
    ppu_fusedStrips(ppu, layer, sy, lx, off, kb, keyM, NULL, NULL, NULL, true, false, false, false);
  } else if(keyM && !maskM && keyS && !maskS) {
    ppu_fusedStrips(ppu, layer, sy, lx, off, kb, keyM, NULL, keyS, NULL, true, false, true, false);
  } else {
    ppu_fusedStrips(ppu, layer, sy, lx, off, kb, keyM, maskM, keyS, maskS,
                    keyM != NULL, maskM != NULL, keyS != NULL, maskS != NULL);
  }
  SNES_PROF_OUT();
}

// Composes line y's main screen (scrKey[0]) and, if needSub, sub screen
// (scrKey[1]): one pass per layer, keeping per pixel the smallest key
// (lowest rank in the mode's layer/priority list).
SNES_HOT static void ppu_composeLine(Ppu* ppu, int y, int actMode, bool needSub) {
  SNES_PROF_IN(SNES_PROF_COMP);
  for(int x = 0; x < 256; x++) scrKey[0][x] = KEY_BACKDROP;
  if(needSub) for(int x = 0; x < 256; x++) scrKey[1][x] = KEY_BACKDROP;
  bool hires56 = ppu->mode == 5 || ppu->mode == 6;
  bool plainMode = ppu->mode != 7 && ppu->mode != 2 && ppu->mode != 4 && !hires56;
  for(int curLayer = 0; curLayer < 5; curLayer++) {
    const uint8_t* rank = rankTab[actMode][curLayer];
    if((rank[0] & rank[1] & rank[2] & rank[3]) == 0xff) continue;   // not in this mode
    Layer* l = &ppu->layer[curLayer];
    bool onM = l->mainScreenEnabled, onS = needSub && l->subScreenEnabled;
    if(!onM && !onS) continue;
    const uint8_t* maskM = onM && l->mainScreenWindowed && winUsed[curLayer] ? winMask[curLayer] : NULL;
    const uint8_t* maskS = onS && l->subScreenWindowed && winUsed[curLayer] ? winMask[curLayer] : NULL;
    // key base per priority index; absent (layer, priority) pairs never win
    uint32_t kb[4];
    for(int p = 0; p < 4; p++) {
      kb[p] = rank[p] == 0xff ? KEY_NONE : ((uint32_t) rank[p] << 16) | ((uint32_t) curLayer << 12);
    }
    if(curLayer == 4) {
      if(onM) ppu_applyObj(ppu, scrKey[0], maskM, kb);
      if(onS) ppu_applyObj(ppu, scrKey[1], maskS, kb);
      continue;
    }
    if(plainMode && !(ppu->bgLayer[curLayer].mosaicEnabled && ppu->mosaicSize > 1)) {
      ppu_fusedBg(ppu, y, curLayer, kb, onM ? scrKey[0] : NULL, maskM, onS ? scrKey[1] : NULL, maskS);
      continue;
    }
    for(int sub = 0; sub < 2; sub++) {
      if(!(sub ? onS : onM)) continue;
      int variant = sub && hires56 ? 1 : 0;
      if(!bgDone[variant][curLayer]) {
        ppu_renderBgLine(ppu, y, curLayer, variant);
        bgDone[variant][curLayer] = true;
      }
      ppu_applyBgLine(scrKey[sub], sub ? maskS : maskM, bgLine[variant][curLayer] + BG_PAD, kb);
    }
  }
  SNES_PROF_OUT();
}

static inline void ppu_pixelColor(Ppu* ppu, int actMode, int pixel, int layer, int* r, int* g, int* b) {
  if(ppu->directColor && layer < 4 && bitDepthsPerMode[actMode][layer] == 8) {
    *r = ((pixel & 0x7) << 2) | ((pixel & 0x100) >> 7);
    *g = ((pixel & 0x38) >> 1) | ((pixel & 0x200) >> 8);
    *b = ((pixel & 0xc0) >> 3) | ((pixel & 0x400) >> 8);
  } else {
    uint16_t color = ppu->cgram[pixel & 0xff];
    *r = color & 0x1f;
    *g = (color >> 5) & 0x1f;
    *b = (color >> 10) & 0x1f;
  }
}


SNES_HOT static void ppu_renderLine(Ppu* ppu, int line);

// ---------------------------------------------------------------------------
// Async rendering (ppu_asyncEnable). One producer (the emulation thread) and
// one consumer (ppu_asyncWorker) share a byte ring of 4-byte aligned records:
//   PPU_REC_VRAM / PPU_REC_CGRAM: header (type | index << 8), value word
//   PPU_REC_LINE: header (type | line << 8), then the register snapshot
//   PPU_REC_LINE_NOOBJ: the same without the (empty) sprite line buffers
//   PPU_REC_FRAME: header, sequence number: every line before it is done
//   PPU_REC_WRAP: rest of the ring unused, continue at offset 0
// Positions are free-running byte counts; the consumer applies writes to its
// own Ppu (shadow) in order, so each line sees VRAM/CGRAM as they were when
// the emulation reached it.
// ---------------------------------------------------------------------------

enum { PPU_REC_VRAM = 1, PPU_REC_CGRAM = 2, PPU_REC_LINE = 3, PPU_REC_WRAP = 4, PPU_REC_FRAME = 5, PPU_REC_LINE_NOOBJ = 6 };
#define PPU_SNAP_BYTES ((offsetof(Ppu, cgram) + 3) & ~(size_t) 3)
#define PPU_SNAP_NOOBJ_BYTES ((offsetof(Ppu, objPixelBuffer) + 3) & ~(size_t) 3)
// About a frame and a half of lines, so the emulation can run ahead through
// the visible lines and the worker catch up during vblank.
#define PPU_RING_BYTES (192 * 1024)

struct PpuAsync {
  Ppu* ppu;           // the emulation's PPU
  Ppu* shadow;        // the worker's copy (registers per line, own VRAM/CGRAM)
  uint8_t* ring;
  uint32_t head;      // written by the producer only
  uint32_t tail;      // written by the consumer only
  uint32_t framesQueued; // producer: last PPU_REC_FRAME seq queued
  uint32_t framesDone;   // consumer: last PPU_REC_FRAME seq reached
  bool shadowPalDirty;
  // ppu_asyncGuard (producer side only)
  const uint16_t* guardField;
  uint32_t guardSeq;
  uint16_t* guardCopy;
  int guardRows;
  bool guardCopied;
};

static inline uint32_t ppu_ringLoad(const uint32_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static inline void ppu_ringStore(uint32_t* p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

// Room for `bytes` at the head (wrapping if needed); waits for the consumer.
static uint8_t* ppu_ringReserve(PpuAsync* a, uint32_t bytes) {
  uint32_t off = a->head % PPU_RING_BYTES;
  if(off + bytes > PPU_RING_BYTES) {
    uint32_t pad = PPU_RING_BYTES - off;
    while(a->head + pad - ppu_ringLoad(&a->tail) > PPU_RING_BYTES) {}
    *(uint32_t*) (a->ring + off) = PPU_REC_WRAP;
    a->head += pad;
    ppu_ringStore(&a->head, a->head);
    off = 0;
  }
  while(a->head + bytes - ppu_ringLoad(&a->tail) > PPU_RING_BYTES) {}
  return a->ring + off;
}

static inline void ppu_ringCommit(PpuAsync* a, uint32_t bytes) {
  ppu_ringStore(&a->head, a->head + bytes);
}

static void ppu_asyncPushWrite(Ppu* ppu, int type, int index, uint16_t value) {
  PpuAsync* a = ppu->async;
  uint32_t* r = (uint32_t*) ppu_ringReserve(a, 8);
  r[0] = type | (index << 8);
  r[1] = value;
  ppu_ringCommit(a, 8);
}

// A guarded field is about to change: save the guarded frame first.
static void ppu_asyncGuardFlush(Ppu* ppu) {
  PpuAsync* a = ppu->async;
  ppu_asyncWaitFrame(ppu, a->guardSeq);
  memcpy(a->guardCopy, a->guardField, (size_t) a->guardRows * 256 * sizeof(uint16_t));
  a->guardField = NULL;
  a->guardCopied = true;
}

static void ppu_asyncBeforeClear(Ppu* ppu) {
  if(ppu->async->guardField) ppu_asyncGuardFlush(ppu);
}

void ppu_asyncGuard(Ppu* ppu, const uint16_t* field, uint32_t seq, uint16_t* copy, int rows) {
  PpuAsync* a = ppu->async;
  a->guardField = field;
  a->guardSeq = seq;
  a->guardCopy = copy;
  a->guardRows = rows;
  a->guardCopied = false;
}

bool ppu_asyncGuardCopied(Ppu* ppu) { return ppu->async->guardCopied; }

bool ppu_asyncGuardRelease(Ppu* ppu) {
  PpuAsync* a = ppu->async;
  bool copied = a->guardCopied;
  a->guardField = NULL;
  a->guardCopied = false;
  return copied;
}

static void ppu_asyncPushLine(Ppu* ppu, int line) {
  PpuAsync* a = ppu->async;
  if(a->guardField == ppu->field[ppu->evenFrame ? 0 : 1]) ppu_asyncGuardFlush(ppu);
  if(!ppu->objLineUsed) {
    uint32_t* r = (uint32_t*) ppu_ringReserve(a, 4 + PPU_SNAP_NOOBJ_BYTES);
    r[0] = PPU_REC_LINE_NOOBJ | (line << 8);
    memcpy(r + 1, ppu, offsetof(Ppu, objPixelBuffer));
    ppu_ringCommit(a, 4 + PPU_SNAP_NOOBJ_BYTES);
    return;
  }
  uint32_t* r = (uint32_t*) ppu_ringReserve(a, 4 + PPU_SNAP_BYTES);
  r[0] = PPU_REC_LINE | (line << 8);
  memcpy(r + 1, ppu, offsetof(Ppu, cgram));
  ppu_ringCommit(a, 4 + PPU_SNAP_BYTES);
}

uint32_t ppu_asyncMarkFrame(Ppu* ppu) {
  PpuAsync* a = ppu->async;
  uint32_t seq = ++a->framesQueued;
  uint32_t* r = (uint32_t*) ppu_ringReserve(a, 8);
  r[0] = PPU_REC_FRAME;
  r[1] = seq;
  ppu_ringCommit(a, 8);
  return seq;
}

uint32_t ppu_asyncFramesDone(Ppu* ppu) {
  return ppu_ringLoad(&ppu->async->framesDone);
}

void ppu_asyncWaitFrame(Ppu* ppu, uint32_t seq) {
  PpuAsync* a = ppu->async;
  while((int32_t) (ppu_ringLoad(&a->framesDone) - seq) < 0) {}
}

void ppu_asyncDrain(Ppu* ppu) {
  PpuAsync* a = ppu->async;
  if(!a) return;
  while(ppu_ringLoad(&a->tail) != a->head) {}
}

// After reset / state load: wait for the worker, then copy the memories.
static void ppu_asyncSync(Ppu* ppu) {
  PpuAsync* a = ppu->async;
  ppu_asyncDrain(ppu);
  memcpy(a->shadow, ppu, sizeof(Ppu));
  a->shadow->async = NULL;
  a->shadowPalDirty = true;
}

PpuAsync* ppu_asyncEnable(Ppu* ppu) {
  PpuAsync* a = SNES_ALLOC_FAST(sizeof(PpuAsync));
  a->ppu = ppu;
  // PSRAM: measured no faster in internal RAM (BG time is compute-bound),
  // and the device needs that RAM for the LCD's DMA buffers
  a->shadow = SNES_ALLOC_SLOW(sizeof(Ppu));
  a->ring = SNES_ALLOC_SLOW(PPU_RING_BYTES);
  a->head = a->tail = 0;
  a->framesQueued = a->framesDone = 0;
  a->guardField = NULL;
  a->guardCopied = false;
  ppu->async = a;
  ppu_asyncSync(ppu);
  return a;
}

// Handles the next queued record, if any; false if there was none.
SNES_HOT bool ppu_asyncStep(PpuAsync* a) {
  Ppu* sh = a->shadow;
  uint32_t tail = a->tail;
  {
    if(ppu_ringLoad(&a->head) == tail) return false;
    const uint32_t* r = (const uint32_t*) (a->ring + tail % PPU_RING_BYTES);
    uint32_t type = r[0] & 0xff;
    uint32_t used;
    if(type == PPU_REC_VRAM) {
      sh->vram[r[0] >> 8] = r[1];
      used = 8;
    } else if(type == PPU_REC_CGRAM) {
      sh->cgram[r[0] >> 8] = r[1];
      ppu_markPal(r[0] >> 8);
      used = 8;
    } else if(type == PPU_REC_LINE || type == PPU_REC_LINE_NOOBJ) {
      // registers as the emulation had them; the shadow keeps its own
      // memories, async handle and palette-cache state
      if(type == PPU_REC_LINE) {
        memcpy(sh, r + 1, offsetof(Ppu, cgram));
      } else {
        memcpy(sh, r + 1, offsetof(Ppu, objPixelBuffer));
        memset(sh->objPixelBuffer, 0, sizeof(sh->objPixelBuffer));
      }
      sh->async = NULL;
      sh->palDirty = a->shadowPalDirty;
      SNES_PROF_IN(SNES_PROF_PPU);
      ppu_renderLine(sh, r[0] >> 8);
      SNES_PROF_OUT();
      a->shadowPalDirty = sh->palDirty;
      used = 4 + (type == PPU_REC_LINE ? PPU_SNAP_BYTES : PPU_SNAP_NOOBJ_BYTES);
    } else if(type == PPU_REC_FRAME) {
      ppu_ringStore(&a->framesDone, r[1]);
      used = 8;
    } else { // PPU_REC_WRAP
      used = PPU_RING_BYTES - tail % PPU_RING_BYTES;
    }
    tail += used;
    ppu_ringStore(&a->tail, tail);
  }
  return true;
}

void ppu_asyncWorker(PpuAsync* a) {
  for(;;) ppu_asyncStep(a);
}

SNES_HOT void ppu_runLine(Ppu* ppu, int line) {
  // called for lines 1-224/239
  memset(ppu->objPixelBuffer, 0, sizeof(ppu->objPixelBuffer));
  ppu->objLineUsed = false;
  if(!ppu->forcedBlank) ppu_evaluateSprites(ppu, line - 1);
  if(ppu->skipLines) return;
  if(ppu->async) {
    ppu_asyncPushLine(ppu, line);
  } else {
    ppu_renderLine(ppu, line);
  }
}

// Everything of ppu_runLine after sprite evaluation (which updates the
// CPU-visible range/time-over flags, so it stays with the emulation).
SNES_HOT static void ppu_renderLine(Ppu* ppu, int line) {
  if(!lutReady) ppu_initLuts();
  if(!rankReady) ppu_initRanks();
  if(ppu->mode == 7) ppu_calculateMode7Starts(ppu, line);
  uint16_t* out = ppu->field[ppu->evenFrame ? 0 : 1] + (line - 1) * 256;
  if(ppu->forcedBlank) {
    memset(out, 0, 256 * sizeof(uint16_t));
    return;
  }
  int actMode = ppu->mode == 1 && ppu->bg3priority ? 8 : ppu->mode;
  actMode = ppu->mode == 7 && ppu->m7extBg ? 9 : actMode;
  bool hires = ppu->pseudoHires || ppu->mode == 5 || ppu->mode == 6;
  memset(bgDone, 0, sizeof(bgDone));
  ppu_buildWindows(ppu);
  bool needSub = ppu->addSubscreen || hires;
  ppu_composeLine(ppu, line, actMode, needSub);
  const uint8_t* colorWin = winUsed[5] ? winMask[5] : NULL;
  const uint8_t* l5 = lut5[ppu->brightness & 15];
  const uint8_t* l6 = lut6[ppu->brightness & 15];
  const uint32_t* mainKey = scrKey[0];
  const uint32_t* subKey = scrKey[1];
  bool direct[6] = {false, false, false, false, false, false};
  for(int l = 0; l < 4; l++) direct[l] = ppu->directColor && bitDepthsPerMode[actMode][l] == 8;

  bool anyMath = ppu->preventMathMode != 3 && (
    ppu->mathEnabled[0] || ppu->mathEnabled[1] || ppu->mathEnabled[2] ||
    ppu->mathEnabled[3] || ppu->mathEnabled[4] || ppu->mathEnabled[5]
  );
  if(!anyMath && ppu->clipMode == 0) {
    // no color math or clipping anywhere on this line: palette -> RGB565
    ppu_updatePalette(ppu);
    bool anyDirect = direct[0] || direct[1] || direct[2] || direct[3];
    for(int x = 0; x < 256; x++) {
      uint32_t k = mainKey[x];
      int layer = (k >> 12) & 0xf;
      if(anyDirect && direct[layer]) {
        int r, g, b;
        ppu_pixelColor(ppu, actMode, k & BGE_PIXEL, layer, &r, &g, &b);
        out[x] = (l5[r] << 11) | (l6[g] << 5) | l5[b];
      } else {
        out[x] = pal565[k & 0xff];
      }
    }
    return;
  }

  // per-line decisions, by color window state [w] and main layer (0-6)
  ppu_updatePalette(ppu);
  bool clipTab[2], mathTab[2][7];
  for(int w = 0; w < 2; w++) {
    clipTab[w] = ppu->clipMode == 3 || (ppu->clipMode == 2 && w) || (ppu->clipMode == 1 && !w);
    bool prevent = ppu->preventMathMode == 3 || (ppu->preventMathMode == 2 && w) || (ppu->preventMathMode == 1 && !w);
    for(int l = 0; l < 7; l++) mathTab[w][l] = l < 6 && ppu->mathEnabled[l] && !prevent;
  }
  const bool addSub = ppu->addSubscreen, subtract = ppu->subtractColor, half = ppu->halfColor;
  const uint32_t fixed = ppu_pack10(ppu->fixedColorR, ppu->fixedColorG, ppu->fixedColorB);

  // Runs of identical inputs (sky, flat backgrounds) give identical output:
  // reuse the previous pixel's when main key, sub key and window state match.
  uint32_t lastK = KEY_NONE, lastSK = 0;
  int lastW = -1;
  uint16_t lastOut = 0;
  for(int x = 0; x < 256; x++) {
    uint32_t k = mainKey[x];
    uint32_t skey = needSub ? subKey[x] : 0;
    int w = colorWin ? colorWin[x] : 0;
    if(k == lastK && skey == lastSK && w == lastW) {
      out[x] = lastOut;
      continue;
    }
    lastK = k;
    lastSK = skey;
    lastW = w;
    int mainLayer = (k >> 12) & 0xf;
    int pv = k & BGE_PIXEL;
    uint32_t c;
    if(direct[mainLayer]) {
      int r, g, b;
      ppu_pixelColor(ppu, actMode, pv, mainLayer, &r, &g, &b);
      c = ppu_pack10(r, g, b);
    } else {
      c = pal10[pv & 0xff];
    }
    if(mainLayer == 4 && pv < 0xc0) mainLayer = 6; // sprites with palette color < 0xc0
    bool mathEnabled = mathTab[w][mainLayer];
    if(!mathEnabled && !clipTab[w] && !direct[k >> 12 & 0xf]) {
      out[x] = lastOut = pal565[pv & 0xff];   // no math, no clipping: the cached conversion
      continue;
    }
    if(clipTab[w]) c = 0;
    if(mathEnabled) {
      int secondLayer = 5; // backdrop
      uint32_t c2 = 0;
      if(addSub) {
        uint32_t sk = subKey[x];
        secondLayer = (sk >> 12) & 0xf;
        int sv = sk & BGE_PIXEL;
        if(direct[secondLayer]) {
          int r, g, b;
          ppu_pixelColor(ppu, actMode, sv, secondLayer, &r, &g, &b);
          c2 = ppu_pack10(r, g, b);
        } else {
          c2 = pal10[sv & 0xff];
        }
      }
      uint32_t a = (addSub && secondLayer != 5) ? c2 : fixed;
      bool halve = half && (secondLayer != 5 || !addSub);
      // per field, as LakeSnes: r +/- a, halved (arithmetic shift), clamped to 0-31
      if(subtract) {
        uint32_t t = c + F10_32 - a;                      // r - a + 32, in 1-63
        uint32_t ge = t & F10_BIT5;                       // fields where r - a >= 0
        uint32_t keep = ge - (ge >> 5);                   // 0x1f in those fields
        uint32_t v = t & F10_LOW5;                        // r - a where >= 0
        c = (halve ? (v >> 1) & F10_LOW5 : v) & keep;
      } else {
        uint32_t t = c + a;                               // 0-62
        if(halve) {
          c = (t >> 1) & F10_LOW5;
        } else {
          uint32_t ge = t & F10_BIT5;                     // fields that overflowed 31
          c = (t | (ge - (ge >> 5))) & F10_LOW5;
        }
      }
    }
    out[x] = lastOut = (l5[c & 0x1f] << 11) | (l6[(c >> 10) & 0x1f] << 5) | l5[(c >> 20) & 0x1f];
  }
}

const uint16_t* ppu_frame(Ppu* ppu, int* height) {
  *height = ppu->frameOverscan ? 239 : 224;
  // interlaced frames show the even field (as LakeSnes' ppu_putPixels)
  return ppu->field[ppu->frameInterlace || ppu->evenFrame ? 0 : 1];
}

static void ppu_handleOPT(Ppu* ppu, int layer, int* lx, int* ly) {
  int x = *lx;
  int y = *ly;
  int column = 0;
  if(ppu->mode == 6) {
    column = ((x - (x & 0xf)) - ((ppu->bgLayer[layer].hScroll * 2) & 0xfff0)) >> 4;
  } else {
    column = ((x - (x & 0x7)) - (ppu->bgLayer[layer].hScroll & 0xfff8)) >> 3;
  }
  if(column > 0) {
    // fetch offset values from layer 3 tilemap
    int valid = layer == 0 ? 0x2000 : 0x4000;
    uint16_t hOffset = ppu_getOffsetValue(ppu, column - 1, 0);
    uint16_t vOffset = 0;
    if(ppu->mode == 4) {
      if(hOffset & 0x8000) {
        vOffset = hOffset;
        hOffset = 0;
      }
    } else {
      vOffset = ppu_getOffsetValue(ppu, column - 1, 1);
    }
    if(ppu->mode == 6) {
      // TODO: not sure if correct
      if(hOffset & valid) *lx = (((hOffset & 0x3f8) + (column * 8)) * 2) | (x & 0xf);
    } else {
      if(hOffset & valid) *lx = ((hOffset & 0x3f8) + (column * 8)) | (x & 0x7);
    }
    // TODO: not sure if correct for interlace
    if(vOffset & valid) *ly = (vOffset & 0x3ff) + (y - ppu->bgLayer[layer].vScroll);
  }
}

static uint16_t ppu_getOffsetValue(Ppu* ppu, int col, int row) {
  int x = col * 8 + ppu->bgLayer[2].hScroll;
  int y = row * 8 + ppu->bgLayer[2].vScroll;
  int tileBits = ppu->bgLayer[2].bigTiles ? 4 : 3;
  int tileHighBit = ppu->bgLayer[2].bigTiles ? 0x200 : 0x100;
  uint16_t tilemapAdr = ppu->bgLayer[2].tilemapAdr + (((y >> tileBits) & 0x1f) << 5 | ((x >> tileBits) & 0x1f));
  if((x & tileHighBit) && ppu->bgLayer[2].tilemapWider) tilemapAdr += 0x400;
  if((y & tileHighBit) && ppu->bgLayer[2].tilemapHigher) tilemapAdr += ppu->bgLayer[2].tilemapWider ? 0x800 : 0x400;
  return ppu->vram[tilemapAdr & 0x7fff];
}

// Pixel of a BG layer at tilemap position (x, y), whatever its priority;
// the tile's priority bit goes to *prio.
static int ppu_bgFetch(Ppu* ppu, int x, int y, int layer, int* prio) {
  // figure out address of tilemap word and read it
  bool wideTiles = ppu->bgLayer[layer].bigTiles || ppu->mode == 5 || ppu->mode == 6;
  int tileBitsX = wideTiles ? 4 : 3;
  int tileHighBitX = wideTiles ? 0x200 : 0x100;
  int tileBitsY = ppu->bgLayer[layer].bigTiles ? 4 : 3;
  int tileHighBitY = ppu->bgLayer[layer].bigTiles ? 0x200 : 0x100;
  uint16_t tilemapAdr = ppu->bgLayer[layer].tilemapAdr + (((y >> tileBitsY) & 0x1f) << 5 | ((x >> tileBitsX) & 0x1f));
  if((x & tileHighBitX) && ppu->bgLayer[layer].tilemapWider) tilemapAdr += 0x400;
  if((y & tileHighBitY) && ppu->bgLayer[layer].tilemapHigher) tilemapAdr += ppu->bgLayer[layer].tilemapWider ? 0x800 : 0x400;
  uint16_t tile = ppu->vram[tilemapAdr & 0x7fff];
  // priority, palette
  *prio = (tile >> 13) & 1;
  int paletteNum = (tile & 0x1c00) >> 10;
  // figure out position within tile
  int row = (tile & 0x8000) ? 7 - (y & 0x7) : (y & 0x7);
  int col = (tile & 0x4000) ? (x & 0x7) : 7 - (x & 0x7);
  int tileNum = tile & 0x3ff;
  if(wideTiles) {
    // if unflipped right half of tile, or flipped left half of tile
    if(((bool) (x & 8)) ^ ((bool) (tile & 0x4000))) tileNum += 1;
  }
  if(ppu->bgLayer[layer].bigTiles) {
    // if unflipped bottom half of tile, or flipped upper half of tile
    if(((bool) (y & 8)) ^ ((bool) (tile & 0x8000))) tileNum += 0x10;
  }
  // read tiledata, ajust palette for mode 0
  int bitDepth = bitDepthsPerMode[ppu->mode][layer];
  if(ppu->mode == 0) paletteNum += 8 * layer;
  // plane 1 (always)
  int paletteSize = 4;
  uint16_t plane1 = ppu->vram[(ppu->bgLayer[layer].tileAdr + ((tileNum & 0x3ff) * 4 * bitDepth) + row) & 0x7fff];
  int pixel = (plane1 >> col) & 1;
  pixel |= ((plane1 >> (8 + col)) & 1) << 1;
  // plane 2 (for 4bpp, 8bpp)
  if(bitDepth > 2) {
    paletteSize = 16;
    uint16_t plane2 = ppu->vram[(ppu->bgLayer[layer].tileAdr + ((tileNum & 0x3ff) * 4 * bitDepth) + 8 + row) & 0x7fff];
    pixel |= ((plane2 >> col) & 1) << 2;
    pixel |= ((plane2 >> (8 + col)) & 1) << 3;
  }
  // plane 3 & 4 (for 8bpp)
  if(bitDepth > 4) {
    paletteSize = 256;
    uint16_t plane3 = ppu->vram[(ppu->bgLayer[layer].tileAdr + ((tileNum & 0x3ff) * 4 * bitDepth) + 16 + row) & 0x7fff];
    pixel |= ((plane3 >> col) & 1) << 4;
    pixel |= ((plane3 >> (8 + col)) & 1) << 5;
    uint16_t plane4 = ppu->vram[(ppu->bgLayer[layer].tileAdr + ((tileNum & 0x3ff) * 4 * bitDepth) + 24 + row) & 0x7fff];
    pixel |= ((plane4 >> col) & 1) << 6;
    pixel |= ((plane4 >> (8 + col)) & 1) << 7;
  }
  // return cgram index, or 0 if transparent, palette number in bits 10-8 for 8-color layers
  return pixel == 0 ? 0 : paletteSize * paletteNum + pixel;
}

static void ppu_calculateMode7Starts(Ppu* ppu, int y) {
  // expand 13-bit values to signed values
  int hScroll = ((int16_t) (ppu->m7matrix[6] << 3)) >> 3;
  int vScroll = ((int16_t) (ppu->m7matrix[7] << 3)) >> 3;
  int xCenter = ((int16_t) (ppu->m7matrix[4] << 3)) >> 3;
  int yCenter = ((int16_t) (ppu->m7matrix[5] << 3)) >> 3;
  // do calculation
  int clippedH = hScroll - xCenter;
  int clippedV = vScroll - yCenter;
  clippedH = (clippedH & 0x2000) ? (clippedH | ~1023) : (clippedH & 1023);
  clippedV = (clippedV & 0x2000) ? (clippedV | ~1023) : (clippedV & 1023);
  if(ppu->bgLayer[0].mosaicEnabled && ppu->mosaicSize > 1) {
    y -= (y - ppu->mosaicStartLine) % ppu->mosaicSize;
  }
  uint8_t ry = ppu->m7yFlip ? 255 - y : y;
  ppu->m7startX = (
    ((ppu->m7matrix[0] * clippedH) & ~63) +
    ((ppu->m7matrix[1] * ry) & ~63) +
    ((ppu->m7matrix[1] * clippedV) & ~63) +
    (xCenter << 8)
  );
  ppu->m7startY = (
    ((ppu->m7matrix[2] * clippedH) & ~63) +
    ((ppu->m7matrix[3] * ry) & ~63) +
    ((ppu->m7matrix[3] * clippedV) & ~63) +
    (yCenter << 8)
  );
}

SNES_HOT static int ppu_getPixelForMode7(Ppu* ppu, int x, int layer, bool priority) {
  uint8_t rx = ppu->m7xFlip ? 255 - x : x;
  int xPos = (ppu->m7startX + ppu->m7matrix[0] * rx) >> 8;
  int yPos = (ppu->m7startY + ppu->m7matrix[2] * rx) >> 8;
  bool outsideMap = xPos < 0 || xPos >= 1024 || yPos < 0 || yPos >= 1024;
  xPos &= 0x3ff;
  yPos &= 0x3ff;
  if(!ppu->m7largeField) outsideMap = false;
  uint8_t tile = outsideMap ? 0 : ppu->vram[(yPos >> 3) * 128 + (xPos >> 3)] & 0xff;
  uint8_t pixel = outsideMap && !ppu->m7charFill ? 0 : ppu->vram[tile * 64 + (yPos & 7) * 8 + (xPos & 7)] >> 8;
  if(layer == 1) {
    if(((bool) (pixel & 0x80)) != priority) return 0;
    return pixel & 0x7f;
  }
  return pixel;
}

SNES_HOT static bool ppu_getWindowState(Ppu* ppu, int layer, int x) {
  if(!ppu->windowLayer[layer].window1enabled && !ppu->windowLayer[layer].window2enabled) {
    return false;
  }
  if(ppu->windowLayer[layer].window1enabled && !ppu->windowLayer[layer].window2enabled) {
    bool test = x >= ppu->window1left && x <= ppu->window1right;
    return ppu->windowLayer[layer].window1inversed ? !test : test;
  }
  if(!ppu->windowLayer[layer].window1enabled && ppu->windowLayer[layer].window2enabled) {
    bool test = x >= ppu->window2left && x <= ppu->window2right;
    return ppu->windowLayer[layer].window2inversed ? !test : test;
  }
  bool test1 = x >= ppu->window1left && x <= ppu->window1right;
  bool test2 = x >= ppu->window2left && x <= ppu->window2right;
  if(ppu->windowLayer[layer].window1inversed) test1 = !test1;
  if(ppu->windowLayer[layer].window2inversed) test2 = !test2;
  switch(ppu->windowLayer[layer].maskLogic) {
    case 0: return test1 || test2;
    case 1: return test1 && test2;
    case 2: return test1 != test2;
    case 3: return test1 == test2;
  }
  return false;
}

// Decoded OAM for the sprite range search (ppu_evaluateSprites runs it for
// all 128 sprites every line): y, height on the line grid, size and signed
// x per sprite, rebuilt when OAM, the sprite size or object interlace
// change (objCacheDirty). Internal RAM; used by the emulation thread only.
typedef struct ObjCache {
  uint8_t y[128];
  uint8_t height[128];
  uint8_t size[128];
  int16_t x[128];
} ObjCache;
static ObjCache* g_obj;

static void ppu_objCacheBuild(Ppu* ppu) {
  if(!g_obj) g_obj = SNES_ALLOC_FAST(sizeof(ObjCache));
  for(int i = 0; i < 128; i++) {
    int index = i * 2;
    int spriteSize = spriteSizes[ppu->objSize][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    int x = ppu->oam[index] & 0xff;
    x |= ((ppu->highOam[index >> 3] >> (index & 7)) & 1) << 8;
    if(x > 255) x -= 512;
    g_obj->y[i] = ppu->oam[index] >> 8;
    g_obj->size[i] = spriteSize;
    g_obj->height[i] = ppu->objInterlace ? spriteSize / 2 : spriteSize;
    g_obj->x[i] = x;
  }
  ppu->objCacheDirty = false;
}

SNES_HOT static void ppu_evaluateSprites(Ppu* ppu, int line) {
  SNES_PROF_IN(SNES_PROF_OBJ);
  // TODO: rectangular sprites, wierdness with sprites at -256
  uint8_t index = ppu->objPriority ? (ppu->oamAdr & 0xfe) : 0;
  int spritesFound = 0;
  int tilesFound = 0;
  uint8_t foundSprites[32] = {};
  // iterate over oam to find sprites in range
  if(ppu->objCacheDirty) ppu_objCacheBuild(ppu);
  const ObjCache* oc = g_obj;
  for(int i = 0; i < 128; i++) {
    int e = index >> 1;
    // check if the sprite is on this line (decoded y / height / x: g_obj)
    uint8_t row = line - oc->y[e];
    if(row < oc->height[e]) {
      // if in x-range, record
      if(oc->x[e] > -(int) oc->size[e]) {
        // break if we found 32 sprites already
        spritesFound++;
        if(spritesFound > 32) {
          ppu->rangeOver = true;
          spritesFound = 32;
          break;
        }
        foundSprites[spritesFound - 1] = index;
      }
    }
    index += 2;
  }
  // iterate over found sprites backwards to fetch max 34 tile slivers
  for(int i = spritesFound; i > 0; i--) {
    index = foundSprites[i - 1];
    uint8_t y = ppu->oam[index] >> 8;
    uint8_t row = line - y;
    int spriteSize = spriteSizes[ppu->objSize][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    int x = ppu->oam[index] & 0xff;
    x |= ((ppu->highOam[index >> 3] >> (index & 7)) & 1) << 8;
    if(x > 255) x -= 512;
    if(x > -spriteSize) {
      // update row according to obj-interlace
      if(ppu->objInterlace) row = row * 2 + (ppu->evenFrame ? 0 : 1);
      // get some data for the sprite and y-flip row if needed
      int tile = ppu->oam[index + 1] & 0xff;
      int palette = (ppu->oam[index + 1] & 0xe00) >> 9;
      bool hFlipped = ppu->oam[index + 1] & 0x4000;
      if(ppu->oam[index + 1] & 0x8000) row = spriteSize - 1 - row;
      // fetch all tiles in x-range
      for(int col = 0; col < spriteSize; col += 8) {
        if(col + x > -8 && col + x < 256) {
          // break if we found > 34 8*1 slivers already
          tilesFound++;
          if(tilesFound > 34) {
            ppu->timeOver = true;
            break;
          }
          // figure out which tile this uses, looping within 16x16 pages, and get it's data
          int usedCol = hFlipped ? spriteSize - 1 - col : col;
          uint8_t usedTile = (((tile >> 4) + (row / 8)) << 4) | (((tile & 0xf) + (usedCol / 8)) & 0xf);
          uint16_t objAdr = (ppu->oam[index + 1] & 0x100) ? ppu->objTileAdr2 : ppu->objTileAdr1;
          uint16_t plane1 = ppu->vram[(objAdr + usedTile * 16 + (row & 0x7)) & 0x7fff];
          uint16_t plane2 = ppu->vram[(objAdr + usedTile * 16 + 8 + (row & 0x7)) & 0x7fff];
          // go over each pixel
          for(int px = 0; px < 8; px++) {
            int shift = hFlipped ? px : 7 - px;
            int pixel = (plane1 >> shift) & 1;
            pixel |= ((plane1 >> (8 + shift)) & 1) << 1;
            pixel |= ((plane2 >> shift) & 1) << 2;
            pixel |= ((plane2 >> (8 + shift)) & 1) << 3;
            // draw it in the buffer if there is a pixel here
            int screenCol = col + x + px;
            if(pixel > 0 && screenCol >= 0 && screenCol < 256) {
              ppu->objPixelBuffer[screenCol] = 0x80 + 16 * palette + pixel;
              ppu->objLineUsed = true;
              ppu->objPriorityBuffer[screenCol] = (ppu->oam[index + 1] & 0x3000) >> 12;
            }
          }
        }
      }
      if(tilesFound > 34) break; // break out of sprite-loop if max tiles found
    }
  }
  SNES_PROF_OUT();
}

static uint16_t ppu_getVramRemap(Ppu* ppu) {
  uint16_t adr = ppu->vramPointer;
  switch(ppu->vramRemapMode) {
    case 0: return adr;
    case 1: return (adr & 0xff00) | ((adr & 0xe0) >> 5) | ((adr & 0x1f) << 3);
    case 2: return (adr & 0xfe00) | ((adr & 0x1c0) >> 6) | ((adr & 0x3f) << 3);
    case 3: return (adr & 0xfc00) | ((adr & 0x380) >> 7) | ((adr & 0x7f) << 3);
  }
  return adr;
}

uint8_t ppu_read(Ppu* ppu, uint8_t adr) {
  switch(adr) {
    case 0x04: case 0x14: case 0x24:
    case 0x05: case 0x15: case 0x25:
    case 0x06: case 0x16: case 0x26:
    case 0x08: case 0x18: case 0x28:
    case 0x09: case 0x19: case 0x29:
    case 0x0a: case 0x1a: case 0x2a: {
      return ppu->ppu1openBus;
    }
    case 0x34:
    case 0x35:
    case 0x36: {
      int result = ppu->m7matrix[0] * (ppu->m7matrix[1] >> 8);
      ppu->ppu1openBus = (result >> (8 * (adr - 0x34))) & 0xff;
      return ppu->ppu1openBus;
    }
    case 0x37: {
      // TODO: only when ppulatch is set
      ppu->hCount = ppu->snes->hPos / 4;
      ppu->vCount = ppu->snes->vPos;
      ppu->countersLatched = true;
      return ppu->snes->openBus;
    }
    case 0x38: {
      uint8_t ret = 0;
      if(ppu->oamInHigh) {
        ret = ppu->highOam[((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite];
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ret = ppu->oam[ppu->oamAdr] & 0xff;
        } else {
          ret = ppu->oam[ppu->oamAdr++] >> 8;
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      ppu->ppu1openBus = ret;
      return ret;
    }
    case 0x39: {
      uint16_t val = ppu->vramReadBuffer;
      if(!ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      ppu->ppu1openBus = val & 0xff;
      return val & 0xff;
    }
    case 0x3a: {
      uint16_t val = ppu->vramReadBuffer;
      if(ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      ppu->ppu1openBus = val >> 8;
      return val >> 8;
    }
    case 0x3b: {
      uint8_t ret = 0;
      if(!ppu->cgramSecondWrite) {
        ret = ppu->cgram[ppu->cgramPointer] & 0xff;
      } else {
        ret = ((ppu->cgram[ppu->cgramPointer++] >> 8) & 0x7f) | (ppu->ppu2openBus & 0x80);
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      ppu->ppu2openBus = ret;
      return ret;
    }
    case 0x3c: {
      uint8_t val = 0;
      if(ppu->hCountSecond) {
        val = ((ppu->hCount >> 8) & 1) | (ppu->ppu2openBus & 0xfe);
      } else {
        val = ppu->hCount & 0xff;
      }
      ppu->hCountSecond = !ppu->hCountSecond;
      ppu->ppu2openBus = val;
      return val;
    }
    case 0x3d: {
      uint8_t val = 0;
      if(ppu->vCountSecond) {
        val = ((ppu->vCount >> 8) & 1) | (ppu->ppu2openBus & 0xfe);
      } else {
        val = ppu->vCount & 0xff;
      }
      ppu->vCountSecond = !ppu->vCountSecond;
      ppu->ppu2openBus = val;
      return val;
    }
    case 0x3e: {
      uint8_t val = 0x1; // ppu1 version (4 bit)
      val |= ppu->ppu1openBus & 0x10;
      val |= ppu->rangeOver << 6;
      val |= ppu->timeOver << 7;
      ppu->ppu1openBus = val;
      return val;
    }
    case 0x3f: {
      uint8_t val = 0x3; // ppu2 version (4 bit)
      val |= ppu->snes->palTiming << 4; // ntsc/pal
      val |= ppu->ppu2openBus & 0x20;
      val |= ppu->countersLatched << 6;
      val |= ppu->evenFrame << 7;
      ppu->countersLatched = false; // TODO: only when ppulatch is set
      ppu->hCountSecond = false;
      ppu->vCountSecond = false;
      ppu->ppu2openBus = val;
      return val;
    }
    default: {
      return ppu->snes->openBus;
    }
  }
}

void ppu_write(Ppu* ppu, uint8_t adr, uint8_t val) {
  switch(adr) {
    case 0x00: {
      // TODO: oam address reset when written on first line of vblank, (and when forced blank is disabled?)
      ppu->brightness = val & 0xf;
      ppu->forcedBlank = val & 0x80;
      break;
    }
    case 0x01: {
      ppu->objSize = val >> 5;
      ppu->objCacheDirty = true;
      ppu->objTileAdr1 = (val & 7) << 13;
      ppu->objTileAdr2 = ppu->objTileAdr1 + (((val & 0x18) + 8) << 9);
      break;
    }
    case 0x02: {
      ppu->oamAdr = val;
      ppu->oamAdrWritten = ppu->oamAdr;
      ppu->oamInHigh = ppu->oamInHighWritten;
      ppu->oamSecondWrite = false;
      break;
    }
    case 0x03: {
      ppu->objPriority = val & 0x80;
      ppu->oamInHigh = val & 1;
      ppu->oamInHighWritten = ppu->oamInHigh;
      ppu->oamAdr = ppu->oamAdrWritten;
      ppu->oamSecondWrite = false;
      break;
    }
    case 0x04: {
      if(ppu->oamInHigh) {
        ppu->highOam[((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite] = val;
        ppu->objCacheDirty = true;
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ppu->oamBuffer = val;
        } else {
          ppu->oam[ppu->oamAdr++] = (val << 8) | ppu->oamBuffer;
          ppu->objCacheDirty = true;
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      break;
    }
    case 0x05: {
      ppu->mode = val & 0x7;
      ppu->bg3priority = val & 0x8;
      ppu->bgLayer[0].bigTiles = val & 0x10;
      ppu->bgLayer[1].bigTiles = val & 0x20;
      ppu->bgLayer[2].bigTiles = val & 0x40;
      ppu->bgLayer[3].bigTiles = val & 0x80;
      break;
    }
    case 0x06: {
      // TODO: mosaic line reset specifics
      ppu->bgLayer[0].mosaicEnabled = val & 0x1;
      ppu->bgLayer[1].mosaicEnabled = val & 0x2;
      ppu->bgLayer[2].mosaicEnabled = val & 0x4;
      ppu->bgLayer[3].mosaicEnabled = val & 0x8;
      ppu->mosaicSize = (val >> 4) + 1;
      ppu->mosaicStartLine = ppu->snes->vPos;
      break;
    }
    case 0x07:
    case 0x08:
    case 0x09:
    case 0x0a: {
      ppu->bgLayer[adr - 7].tilemapWider = val & 0x1;
      ppu->bgLayer[adr - 7].tilemapHigher = val & 0x2;
      ppu->bgLayer[adr - 7].tilemapAdr = (val & 0xfc) << 8;
      break;
    }
    case 0x0b: {
      ppu->bgLayer[0].tileAdr = (val & 0xf) << 12;
      ppu->bgLayer[1].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0c: {
      ppu->bgLayer[2].tileAdr = (val & 0xf) << 12;
      ppu->bgLayer[3].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0d: {
      ppu->m7matrix[6] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-HOFS
    }
    case 0x0f:
    case 0x11:
    case 0x13: {
      ppu->bgLayer[(adr - 0xd) / 2].hScroll = ((val << 8) | (ppu->scrollPrev & 0xf8) | (ppu->scrollPrev2 & 0x7)) & 0x3ff;
      ppu->scrollPrev = val;
      ppu->scrollPrev2 = val;
      break;
    }
    case 0x0e: {
      ppu->m7matrix[7] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-VOFS
    }
    case 0x10:
    case 0x12:
    case 0x14: {
      ppu->bgLayer[(adr - 0xe) / 2].vScroll = ((val << 8) | ppu->scrollPrev) & 0x3ff;
      ppu->scrollPrev = val;
      break;
    }
    case 0x15: {
      if((val & 3) == 0) {
        ppu->vramIncrement = 1;
      } else if((val & 3) == 1) {
        ppu->vramIncrement = 32;
      } else {
        ppu->vramIncrement = 128;
      }
      ppu->vramRemapMode = (val & 0xc) >> 2;
      ppu->vramIncrementOnHigh = val & 0x80;
      break;
    }
    case 0x16: {
      ppu->vramPointer = (ppu->vramPointer & 0xff00) | val;
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x17: {
      ppu->vramPointer = (ppu->vramPointer & 0x00ff) | (val << 8);
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x18: {
      // TODO: vram access during rendering (also cgram and oam)
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0xff00) | val;
      if(ppu->async) ppu_asyncPushWrite(ppu, PPU_REC_VRAM, vramAdr & 0x7fff, ppu->vram[vramAdr & 0x7fff]);
      if(!ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x19: {
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0x00ff) | (val << 8);
      if(ppu->async) ppu_asyncPushWrite(ppu, PPU_REC_VRAM, vramAdr & 0x7fff, ppu->vram[vramAdr & 0x7fff]);
      if(ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x1a: {
      ppu->m7largeField = val & 0x80;
      ppu->m7charFill = val & 0x40;
      ppu->m7yFlip = val & 0x2;
      ppu->m7xFlip = val & 0x1;
      break;
    }
    case 0x1b:
    case 0x1c:
    case 0x1d:
    case 0x1e: {
      ppu->m7matrix[adr - 0x1b] = (val << 8) | ppu->m7prev;
      ppu->m7prev = val;
      break;
    }
    case 0x1f:
    case 0x20: {
      ppu->m7matrix[adr - 0x1b] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      break;
    }
    case 0x21: {
      ppu->cgramPointer = val;
      ppu->cgramSecondWrite = false;
      break;
    }
    case 0x22: {
      if(!ppu->cgramSecondWrite) {
        ppu->cgramBuffer = val;
      } else {
        if(ppu->async) ppu_asyncPushWrite(ppu, PPU_REC_CGRAM, ppu->cgramPointer, (val << 8) | ppu->cgramBuffer);
        else ppu_markPal(ppu->cgramPointer);   // (the render thread's: async marks it on replay)
        ppu->cgram[ppu->cgramPointer++] = (val << 8) | ppu->cgramBuffer;
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      break;
    }
    case 0x23:
    case 0x24:
    case 0x25: {
      ppu->windowLayer[(adr - 0x23) * 2].window1inversed = val & 0x1;
      ppu->windowLayer[(adr - 0x23) * 2].window1enabled = val & 0x2;
      ppu->windowLayer[(adr - 0x23) * 2].window2inversed = val & 0x4;
      ppu->windowLayer[(adr - 0x23) * 2].window2enabled = val & 0x8;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window1inversed = val & 0x10;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window1enabled = val & 0x20;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window2inversed = val & 0x40;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window2enabled = val & 0x80;
      break;
    }
    case 0x26: {
      ppu->window1left = val;
      break;
    }
    case 0x27: {
      ppu->window1right = val;
      break;
    }
    case 0x28: {
      ppu->window2left = val;
      break;
    }
    case 0x29: {
      ppu->window2right = val;
      break;
    }
    case 0x2a: {
      ppu->windowLayer[0].maskLogic = val & 0x3;
      ppu->windowLayer[1].maskLogic = (val >> 2) & 0x3;
      ppu->windowLayer[2].maskLogic = (val >> 4) & 0x3;
      ppu->windowLayer[3].maskLogic = (val >> 6) & 0x3;
      break;
    }
    case 0x2b: {
      ppu->windowLayer[4].maskLogic = val & 0x3;
      ppu->windowLayer[5].maskLogic = (val >> 2) & 0x3;
      break;
    }
    case 0x2c: {
      ppu->layer[0].mainScreenEnabled = val & 0x1;
      ppu->layer[1].mainScreenEnabled = val & 0x2;
      ppu->layer[2].mainScreenEnabled = val & 0x4;
      ppu->layer[3].mainScreenEnabled = val & 0x8;
      ppu->layer[4].mainScreenEnabled = val & 0x10;
      break;
    }
    case 0x2d: {
      ppu->layer[0].subScreenEnabled = val & 0x1;
      ppu->layer[1].subScreenEnabled = val & 0x2;
      ppu->layer[2].subScreenEnabled = val & 0x4;
      ppu->layer[3].subScreenEnabled = val & 0x8;
      ppu->layer[4].subScreenEnabled = val & 0x10;
      break;
    }
    case 0x2e: {
      ppu->layer[0].mainScreenWindowed = val & 0x1;
      ppu->layer[1].mainScreenWindowed = val & 0x2;
      ppu->layer[2].mainScreenWindowed = val & 0x4;
      ppu->layer[3].mainScreenWindowed = val & 0x8;
      ppu->layer[4].mainScreenWindowed = val & 0x10;
      break;
    }
    case 0x2f: {
      ppu->layer[0].subScreenWindowed = val & 0x1;
      ppu->layer[1].subScreenWindowed = val & 0x2;
      ppu->layer[2].subScreenWindowed = val & 0x4;
      ppu->layer[3].subScreenWindowed = val & 0x8;
      ppu->layer[4].subScreenWindowed = val & 0x10;
      break;
    }
    case 0x30: {
      ppu->directColor = val & 0x1;
      ppu->addSubscreen = val & 0x2;
      ppu->preventMathMode = (val & 0x30) >> 4;
      ppu->clipMode = (val & 0xc0) >> 6;
      break;
    }
    case 0x31: {
      ppu->subtractColor = val & 0x80;
      ppu->halfColor = val & 0x40;
      for(int i = 0; i < 6; i++) {
        ppu->mathEnabled[i] = val & (1 << i);
      }
      break;
    }
    case 0x32: {
      if(val & 0x80) ppu->fixedColorB = val & 0x1f;
      if(val & 0x40) ppu->fixedColorG = val & 0x1f;
      if(val & 0x20) ppu->fixedColorR = val & 0x1f;
      break;
    }
    case 0x33: {
      ppu->interlace = val & 0x1;
      ppu->objInterlace = val & 0x2;
      ppu->objCacheDirty = true;
      ppu->overscan = val & 0x4;
      ppu->pseudoHires = val & 0x8;
      ppu->m7extBg = val & 0x40;
      break;
    }
    default: {
      break;
    }
  }
}
