
#ifndef PPU_H
#define PPU_H

#include <stdint.h>
#include <stdbool.h>

typedef struct Ppu Ppu;
typedef struct PpuAsync PpuAsync;

#include "snes.h"
#include "statehandler.h"

typedef struct BgLayer {
  uint16_t hScroll;
  uint16_t vScroll;
  bool tilemapWider;
  bool tilemapHigher;
  uint16_t tilemapAdr;
  uint16_t tileAdr;
  bool bigTiles;
  bool mosaicEnabled;
} BgLayer;

typedef struct Layer {
  bool mainScreenEnabled;
  bool subScreenEnabled;
  bool mainScreenWindowed;
  bool subScreenWindowed;
} Layer;

typedef struct WindowLayer {
  bool window1enabled;
  bool window2enabled;
  bool window1inversed;
  bool window2inversed;
  uint8_t maskLogic;
} WindowLayer;

struct Ppu {
  Snes* snes;
  // vram access
  uint16_t vramPointer;
  bool vramIncrementOnHigh;
  uint16_t vramIncrement;
  uint8_t vramRemapMode;
  uint16_t vramReadBuffer;
  // cgram access
  bool palDirty; // cgram changed since the renderer's palette cache was built
  uint8_t cgramPointer;
  bool cgramSecondWrite;
  uint8_t cgramBuffer;
  // oam access
  uint8_t oamAdr;
  uint8_t oamAdrWritten;
  bool oamInHigh;
  bool oamInHighWritten;
  bool oamSecondWrite;
  uint8_t oamBuffer;
  // object/sprites
  bool objPriority;
  uint16_t objTileAdr1;
  uint16_t objTileAdr2;
  uint8_t objSize;
  bool timeOver;
  bool rangeOver;
  bool objCacheDirty;   // OAM / sprite size / interlace changed (ppu_objCacheBuild)
  bool objInterlace;
  // background layers
  BgLayer bgLayer[4];
  uint8_t scrollPrev;
  uint8_t scrollPrev2;
  uint8_t mosaicSize;
  uint8_t mosaicStartLine;
  // layers
  Layer layer[5];
  // mode 7
  int16_t m7matrix[8]; // a, b, c, d, x, y, h, v
  uint8_t m7prev;
  bool m7largeField;
  bool m7charFill;
  bool m7xFlip;
  bool m7yFlip;
  bool m7extBg;
  // mode 7 internal
  int32_t m7startX;
  int32_t m7startY;
  // windows
  WindowLayer windowLayer[6];
  uint8_t window1left;
  uint8_t window1right;
  uint8_t window2left;
  uint8_t window2right;
  // color math
  uint8_t clipMode;
  uint8_t preventMathMode;
  bool addSubscreen;
  bool subtractColor;
  bool halfColor;
  bool mathEnabled[6];
  uint8_t fixedColorR;
  uint8_t fixedColorG;
  uint8_t fixedColorB;
  // settings
  bool forcedBlank;
  uint8_t brightness;
  uint8_t mode;
  bool bg3priority;
  bool evenFrame;
  bool pseudoHires;
  bool overscan;
  bool frameOverscan; // if we are overscanning this frame (determined at 0,225)
  bool interlace;
  bool frameInterlace; // if we are interlacing this frame (determined at start vblank)
  bool directColor;
  // latching
  uint16_t hCount;
  uint16_t vCount;
  bool hCountSecond;
  bool vCountSecond;
  bool countersLatched;
  uint8_t ppu1openBus;
  uint8_t ppu2openBus;
  // output: 256 x 239 RGB565 per field (even, odd frame)
  uint16_t* field[2];
  // non-NULL: lines are rendered by another thread (ppu_asyncWorker)
  PpuAsync* async;
  // frame skipping (snescore_skip_render): skipNext is the request, taken
  // as skipLines at the start of each frame (ppu_handleFrameStart), so a
  // frame is drawn or skipped as a whole even when snes_runFrame returns
  // in its middle. Skipped lines aren't rendered (or queued); sprites are
  // still evaluated, as their flags are CPU-visible.
  bool skipNext;
  bool skipLines;
  // sprite line buffers, filled by ppu_evaluateSprites; objLineUsed says
  // whether it put anything in them for the current line (the async line
  // snapshot leaves them out when not). Kept last before the big arrays,
  // so the snapshot can stop short of them.
  bool objLineUsed;
  uint8_t objPixelBuffer[256];
  uint8_t objPriorityBuffer[256];
  // big arrays last: keeps the hot fields above at small offsets (cheap loads)
  uint16_t cgram[0x100];
  uint16_t oam[0x100];
  uint8_t highOam[0x20];
  uint16_t vram[0x8000];
};

Ppu* ppu_init(Snes* snes);
void ppu_free(Ppu* ppu);
void ppu_reset(Ppu* ppu);
void ppu_handleState(Ppu* ppu, StateHandler* sh);
bool ppu_checkOverscan(Ppu* ppu);
void ppu_handleVblank(Ppu* ppu);
void ppu_handleFrameStart(Ppu* ppu);
void ppu_runLine(Ppu* ppu, int line);
uint8_t ppu_read(Ppu* ppu, uint8_t adr);
void ppu_write(Ppu* ppu, uint8_t adr, uint8_t val);
// The frame to show (main screen, RGB565) and its height (224 or 239).
// With async rendering, call ppu_asyncDrain first.
const uint16_t* ppu_frame(Ppu* ppu, int* height);

// Async rendering: the emulating thread evaluates sprites and queues, per
// line, a snapshot of the PPU registers (the struct up to cgram) plus every
// VRAM/CGRAM write in order; a worker thread replays the writes on its own
// copy of the PPU and renders each line from its snapshot. Same output as
// rendering in place.
PpuAsync* ppu_asyncEnable(Ppu* ppu);   // returns the handle for the worker
void ppu_asyncWorker(PpuAsync* a);      // never returns; run it on the other core
bool ppu_asyncStep(PpuAsync* a);        // one record, if any (to share a worker loop)
void ppu_asyncDrain(Ppu* ppu);         // waits until every queued line is rendered
// Pipelining: mark the end of a frame's lines (returns its sequence number);
// wait until the worker has passed a mark.
uint32_t ppu_asyncMarkFrame(Ppu* ppu);
void ppu_asyncWaitFrame(Ppu* ppu, uint32_t seq);
uint32_t ppu_asyncFramesDone(Ppu* ppu);   // last frame mark the worker has passed
// Until released, before any line is queued for `field` (or the fields are
// cleared), wait for frame `seq` and copy the field's first `rows` rows to
// `copy`. Release says whether that copy happened.
void ppu_asyncGuard(Ppu* ppu, const uint16_t* field, uint32_t seq, uint16_t* copy, int rows);
bool ppu_asyncGuardRelease(Ppu* ppu);
bool ppu_asyncGuardCopied(Ppu* ppu);   // the copy happened (guard still held)

#endif
