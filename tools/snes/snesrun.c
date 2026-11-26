// Headless SNES runner: the measuring stick for the yomogame SNES core.
//
//   snesrun ROM [options]
//     -n N            frames to run (default 600)
//     -i FILE         input script (see below)
//     -c FILE         write "frame crc32 ms" per frame (video CRC, emulation
//                     time) to FILE
//     -a FILE         write audio as raw s16le stereo 32040 Hz to FILE
//     -p F:FILE.png   save frame F as PNG (repeatable)
//     -s F:FILE       save state just before frame F runs
//     -l FILE         load state FILE after the ROM (use with -f)
//     -f F            number of the first frame run (default 0): input-script
//                     frame numbers stay absolute, so `-s F:x` then
//                     `-l x -f F` resumes the same run at frame F
//     -q              no per-run summary on stdout (just the final hash)
//     -t              render PPU lines on a second thread (if the core can)
//     -P              with -t: fetch each frame one frame late (pipelined,
//                     as the device does); hashes must not change
//     -k N            frame skipping: ask to render only frames whose number
//                     is a multiple of N (taken at the frame's start); the
//                     frames not drawn are left out of the CRC log and hash
//
// Input script: one "<frame> <buttons>" per line; the buttons are held from
// that frame until the next line. Buttons: B Y SELECT START UP DOWN LEFT
// RIGHT A X L R joined by '+', or '-' for none. '#' starts a comment.
//   60  START
//   66  -
//   200 RIGHT+B
//
// Output (stdout): core name, frames, wall time, avg/max ms per frame, and
// hashes over every frame's video (vhash) and audio (ahash), so two runs (or
// two cores) compare with one line. -q prints just "vhash ahash".
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#include "../../src/snes/snescore.h"

#define AUDIO_PER_FRAME 534   // 32040 Hz / 60 (NTSC), close enough for logging

// ---------------------------------------------------------------- crc32
static uint32_t crc_table[256];
static void crc_init(void) {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
    crc_table[i] = c;
  }
}
static uint32_t crc32_update(uint32_t crc, const void* data, size_t len) {
  const uint8_t* p = data;
  crc = ~crc;
  while (len--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
  return ~crc;
}

// ---------------------------------------------------------------- png
// Uncompressed (stored deflate) RGB PNG: no zlib dependency.
static void be32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void png_chunk(FILE* f, const char* type, const uint8_t* data, uint32_t len) {
  uint8_t hdr[8];
  be32(hdr, len);
  memcpy(hdr + 4, type, 4);
  fwrite(hdr, 1, 8, f);
  if (len) fwrite(data, 1, len, f);
  uint32_t crc = crc32_update(0, type, 4);
  crc = crc32_update(crc, data, len);
  uint8_t c[4];
  be32(c, crc);
  fwrite(c, 1, 4, f);
}
static bool write_png(const char* path, const uint16_t* px, int w, int h) {
  FILE* f = fopen(path, "wb");
  if (!f) return false;
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  fwrite(sig, 1, 8, f);
  uint8_t ihdr[13];
  be32(ihdr, w); be32(ihdr + 4, h);
  ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
  png_chunk(f, "IHDR", ihdr, 13);

  size_t row = (size_t)w * 3 + 1, raw_len = row * h;
  uint8_t* raw = malloc(raw_len);
  for (int y = 0; y < h; y++) {
    uint8_t* r = raw + y * row;
    *r++ = 0;
    for (int x = 0; x < w; x++) {
      uint16_t c = px[y * w + x];
      uint8_t R = (c >> 11) & 31, G = (c >> 5) & 63, B = c & 31;
      *r++ = (R << 3) | (R >> 2); *r++ = (G << 2) | (G >> 4); *r++ = (B << 3) | (B >> 2);
    }
  }
  size_t nblk = (raw_len + 65534) / 65535;
  size_t z_len = 2 + raw_len + nblk * 5 + 4;
  uint8_t* z = malloc(z_len), *zp = z;
  *zp++ = 0x78; *zp++ = 0x01;
  uint32_t a = 1, b = 0;
  for (size_t off = 0; off < raw_len;) {
    size_t n = raw_len - off > 65535 ? 65535 : raw_len - off;
    *zp++ = (off + n == raw_len);
    *zp++ = n & 0xff; *zp++ = n >> 8; *zp++ = ~n & 0xff; *zp++ = (~n >> 8) & 0xff;
    memcpy(zp, raw + off, n);
    for (size_t i = 0; i < n; i++) { a = (a + raw[off + i]) % 65521; b = (b + a) % 65521; }
    zp += n; off += n;
  }
  be32(zp, (b << 16) | a); zp += 4;
  png_chunk(f, "IDAT", z, (uint32_t)(zp - z));
  png_chunk(f, "IEND", NULL, 0);
  free(raw); free(z);
  return fclose(f) == 0;
}

// ---------------------------------------------------------------- input
typedef struct { int frame; uint16_t pad; } InputEvent;
static InputEvent* g_events;
static int g_nevents;

static uint16_t parse_buttons(const char* s, int line) {
  static const char* names[12] = {"B", "Y", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "A", "X", "L", "R"};
  if (strcmp(s, "-") == 0) return 0;
  uint16_t pad = 0;
  char buf[128];
  snprintf(buf, sizeof(buf), "%s", s);
  for (char* tok = strtok(buf, "+"); tok; tok = strtok(NULL, "+")) {
    int i;
    for (i = 0; i < 12 && strcmp(tok, names[i]) != 0; i++) {}
    if (i == 12) { fprintf(stderr, "input line %d: unknown button '%s'\n", line, tok); exit(2); }
    pad |= 1 << i;
  }
  return pad;
}

static void load_input(const char* path) {
  FILE* f = fopen(path, "r");
  if (!f) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); exit(2); }
  char line[256];
  int ln = 0, cap = 0;
  while (fgets(line, sizeof(line), f)) {
    ln++;
    char* hash = strchr(line, '#');
    if (hash) *hash = 0;
    int frame;
    char btn[128];
    if (sscanf(line, "%d %127s", &frame, btn) != 2) continue;
    if (g_nevents == cap) { cap = cap ? cap * 2 : 32; g_events = realloc(g_events, cap * sizeof(*g_events)); }
    g_events[g_nevents++] = (InputEvent){frame, parse_buttons(btn, ln)};
  }
  fclose(f);
}

// ---------------------------------------------------------------- main
typedef struct { int frame; const char* path; } Snap;

// Folds one output frame into the video hash, CRC log and snapshots.
static void video_frame(int f, const uint16_t* frame, int h, uint32_t* vhash, FILE* crc_f,
                        const Snap* snaps, int nsnaps, double ms) {
  uint32_t crc = crc32_update(0, frame, SNESCORE_W * SNESCORE_H * sizeof(uint16_t));
  *vhash = crc32_update(*vhash, &crc, sizeof(crc));
  if (crc_f) fprintf(crc_f, "%d %08x %.3f\n", f, crc, ms);
  for (int s = 0; s < nsnaps; s++) {
    if (snaps[s].frame == f && !write_png(snaps[s].path, frame, SNESCORE_W, h))
      fprintf(stderr, "failed to write %s\n", snaps[s].path);
  }
}

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static uint8_t* read_file(const char* path, int* len) {
  FILE* f = fopen(path, "rb");
  if (!f) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); exit(2); }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t* d = malloc(n);
  if (fread(d, 1, n, f) != (size_t)n) { fprintf(stderr, "%s: short read\n", path); exit(2); }
  fclose(f);
  *len = (int)n;
  return d;
}

static void* worker_main(void* h) {
  snescore_async_worker(h);
  return NULL;
}

static void usage(void) {
  fprintf(stderr, "usage: snesrun ROM [-n frames] [-i input.txt] [-c crc.txt] [-a audio.raw] [-p F:out.png]... [-s F:state] [-l state -f F] [-t] [-q]\n");
  exit(2);
}

int main(int argc, char** argv) {
  const char* rom_path = NULL, *crc_path = NULL, *audio_path = NULL;
  const char* load_path = NULL, *save_path = NULL;
  int frames = 600, first = 0, save_at = -1, render_every = 1;
  bool quiet = false, threaded = false, pipelined = false;
  Snap snaps[64];
  int nsnaps = 0;

  for (int i = 1; i < argc; i++) {
    const char* a = argv[i];
    if (a[0] != '-') { rom_path = a; continue; }
    if (strcmp(a, "-q") == 0) { quiet = true; continue; }
    if (strcmp(a, "-t") == 0) { threaded = true; continue; }
    if (strcmp(a, "-P") == 0) { pipelined = true; continue; }
    if (i + 1 >= argc) usage();
    const char* v = argv[++i];
    switch (a[1]) {
      case 'n': frames = atoi(v); break;
      case 'i': load_input(v); break;
      case 'c': crc_path = v; break;
      case 'a': audio_path = v; break;
      case 'l': load_path = v; break;
      case 'f': first = atoi(v); break;
      case 'k': render_every = atoi(v) > 0 ? atoi(v) : 1; break;
      case 's': {
        const char* colon = strchr(v, ':');
        if (!colon) usage();
        save_at = atoi(v);
        save_path = colon + 1;
        break;
      }
      case 'p': {
        const char* colon = strchr(v, ':');
        if (!colon || nsnaps == 64) usage();
        snaps[nsnaps++] = (Snap){atoi(v), colon + 1};
        break;
      }
      default: usage();
    }
  }
  if (!rom_path) usage();

  crc_init();
  int rom_len;
  uint8_t* rom = read_file(rom_path, &rom_len);
  if (!snescore_init()) { fprintf(stderr, "core init failed\n"); return 1; }
  if (threaded) {
    void* h = snescore_async_enable();
    pthread_t th;
    if (!h || pthread_create(&th, NULL, worker_main, h) != 0) { fprintf(stderr, "no threaded rendering\n"); return 1; }
  }
  if (!snescore_load_owned(rom, rom_len)) { fprintf(stderr, "ROM load failed\n"); return 1; }
  if (load_path) {
    int st_len;
    uint8_t* st = read_file(load_path, &st_len);
    if (!snescore_load_state(st, st_len)) { fprintf(stderr, "%s: state load failed\n", load_path); return 1; }
    free(st);
  }

  FILE* crc_f = crc_path ? fopen(crc_path, "w") : NULL;
  FILE* audio_f = audio_path ? fopen(audio_path, "wb") : NULL;
  static uint16_t frame[SNESCORE_W * SNESCORE_H];
  static int16_t audio[AUDIO_PER_FRAME * 2];

  uint32_t vhash = 0, ahash = 0;
  double prev_dt = 0;
  double total = 0, worst = 0;
  int ev = 0;
  uint16_t pad = 0;
  for (int f = first; f < first + frames; f++) {
    if (f == save_at) {
      uint8_t* st;
      int n = snescore_save_state(&st);
      FILE* sf = fopen(save_path, "wb");
      if (!sf || fwrite(st, 1, n, sf) != (size_t)n || fclose(sf) != 0) { fprintf(stderr, "%s: write failed\n", save_path); return 1; }
      free(st);
    }
    while (ev < g_nevents && g_events[ev].frame <= f) pad = g_events[ev++].pad;
    snescore_set_pad(pad);
    snescore_skip_render(f % render_every != 0);

    double t0 = now_ms();
    snescore_run_frame();
    double dt = now_ms() - t0;
    total += dt;
    if (dt > worst) worst = dt;

    bool rendered = snescore_frame_rendered();
    if (!pipelined) {
      if (rendered) {
        int h = snescore_frame(frame);
        video_frame(f, frame, h, &vhash, crc_f, snaps, nsnaps, dt);
      }
    } else {
      int h = snescore_prev_frame(frame);
      if (h) video_frame(f - 1, frame, h, &vhash, crc_f, snaps, nsnaps, prev_dt);
      prev_dt = dt;
    }
    snescore_samples(audio, AUDIO_PER_FRAME);
    ahash = crc32_update(ahash, audio, sizeof(audio));
    if (audio_f) fwrite(audio, sizeof(int16_t), AUDIO_PER_FRAME * 2, audio_f);
  }
  if (pipelined && frames > 0 && snescore_frame_rendered()) {
    int h = snescore_frame(frame);   // the last one
    video_frame(first + frames - 1, frame, h, &vhash, crc_f, snaps, nsnaps, prev_dt);
  }
  if (crc_f) fclose(crc_f);
  if (audio_f) fclose(audio_f);

  if (quiet) {
    printf("%08x %08x\n", vhash, ahash);
  } else {
    printf("core=%s frames=%d total=%.1fms avg=%.3fms max=%.3fms vhash=%08x ahash=%08x\n",
           snescore_name(), frames, total, total / frames, worst, vhash, ahash);
  }
  return 0;
}
