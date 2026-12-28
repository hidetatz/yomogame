#pragma once

#include <audio.h>

#include <Arduino.h>
#include <string.h>
#include <math.h>

#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

struct Command {
  enum Type : uint8_t {
    PlayCursorSFX, PlayCountdownSFX, PlayHardDropSFX, PlayHoldSFX,
    PlayClearLines123SFX, PlayTetrisSFX, PlayPauseSFX, PlayResumeSFX,
    PlayCancelSFX, PlaySuccessSFX, PlayFailSFX, PlayYakuSFX, PlayKoikoiSFX, StartBGM, StopBGM
  } type;
};

class SFX {
  public:
    int16_t* pcm{nullptr};
    uint32_t length{0};

    SFX() = default;
    SFX(const SFX&) = delete;
    SFX& operator=(const SFX&) = delete;
    ~SFX() { free(pcm); }

    void load(const char* filepath) {
      File f = LittleFS.open(filepath, "r");
      if (!f) {
        Serial.printf("file %s not found\n", filepath);
        abort();
      }
      size_t bytes = f.size();
      free(pcm);
      // PSRAM: they are kept for good (read at 22kHz, PSRAM does)
      pcm = (int16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!pcm) {
        Serial.printf("[audio] no memory for %s (%u bytes): silent\n", filepath, (unsigned)bytes);
        length = 0;
        f.close();
        return;
      }
      f.read((uint8_t*)pcm, bytes);
      length = bytes / 2;
      f.close();
    }

    // n samples of room (PSRAM), zeroed, to synthesize into.
    bool alloc(uint32_t n) {
      free(pcm);
      pcm = (int16_t*)heap_caps_calloc(n, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      length = pcm ? n : 0;
      return pcm != nullptr;
    }

    // Scales it so its loudest sample is peak (the files' sounds peak
    // about 22000: the synthesized ones as loud as they).
    void normalize(int peak) {
      if (!pcm) return;
      int m = 1;
      for (uint32_t i = 0; i < length; i++) m = max(m, abs((int)pcm[i]));
      for (uint32_t i = 0; i < length; i++) pcm[i] = (int16_t)((int32_t)pcm[i] * peak / m);
    }

    // Adds a bell's note at t seconds: f Hz with two overtones, dying away
    // over tau seconds (rate: samples a second). Cheap per sample (each
    // partial a two-term recurrence, the decay a multiply) and yielding now
    // and then: it runs on the loading task, which must not hold its core.
    void bell(float t, float f, float amp, float tau, int rate) {
      if (!pcm) return;
      uint32_t i0 = (uint32_t)(t * rate), n = (uint32_t)(tau * 5 * rate);
      float k[3], y1[3], y2[3];
      for (int p = 0; p < 3; p++) {
        float w = 6.2831853f * f * (p + 1) / rate;
        k[p] = 2.0f * cosf(w);
        y1[p] = 0.0f;           // sin(0)
        y2[p] = -sinf(w);       // sin(-w)
      }
      const float gain[3] = {1.0f, 0.45f, 0.2f};
      float e = amp, decay = expf(-1.0f / (tau * rate));
      for (uint32_t i = 0; i < n && i0 + i < length; i++) {
        float v = 0.0f;
        for (int p = 0; p < 3; p++) {
          float y = k[p] * y1[p] - y2[p];
          y2[p] = y1[p];
          y1[p] = y;
          v += gain[p] * y;
        }
        float att = i < 40 ? i / 40.0f : 1.0f;
        int32_t a = pcm[i0 + i] + (int32_t)(v * e * att);
        pcm[i0 + i] = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
        e *= decay;
        if ((i & 4095) == 4095) vTaskDelay(1);
      }
    }
};

struct Voice { const int16_t* pcm; uint32_t len; uint32_t pos; };

class Sound {
  public:
    Sound(audio::Audio& audio) : audio(audio) {
      queue = xQueueCreate(24, sizeof(Command));
      fade_step = 1.0f / (audio.sample_rate * fade_ms / 1000.0f);
    }

    // The scene clears the audio source before deleting this.
    ~Sound() {
      if (bgm) bgm.close();
      if (queue) vQueueDelete(queue);
    }

    // The sound effects are loaded once (~0.5s from LittleFS) and kept in
    // PSRAM until power-off; preload() loads them on a background task
    // while the game-select screen shows, so opening Tetris doesn't wait.
    // Anything else using LittleFS (and the SNES scene, which unmounts it)
    // waits for that with wait_loaded().
    static void preload() {
      static bool started = false;
      if (started) return;
      started = true;
      xTaskCreatePinnedToCore([](void*) { load_all(); vTaskDelete(nullptr); }, "sfxload", 4096, nullptr, 1, nullptr, 0);
    }

    static void wait_loaded() { load_all(); }

    void begin() {
      load_all();
      audio.set_source(&Sound::fill_trampoline, this);
    }

  private:
    static SemaphoreHandle_t load_lock() {
      static SemaphoreHandle_t m = xSemaphoreCreateMutex();
      return m;
    }

    static void load_all() {
      xSemaphoreTake(load_lock(), portMAX_DELAY);
      static bool loaded = false;
      if (!loaded) {
        if (!LittleFS.begin(false)) Serial.println("[audio] LittleFS mount failed — run: pio run -t uploadfs");
        cursor.load("/tetris/sfx_cursor.raw");
        countdown.load("/tetris/sfx_countdown.raw");
        hard_drop.load("/tetris/sfx_hard_drop.raw");
        hold.load("/tetris/sfx_hold.raw");
        clear_lines_123.load("/tetris/sfx_clear_lines_123.raw");
        tetris.load("/tetris/sfx_tetris.raw");
        resume.load("/tetris/sfx_resume.raw");
        cancel.load("/tetris/sfx_cancel.raw");
        success.load("/tetris/sfx_success.raw");
        fail.load("/tetris/sfx_fail.raw");
        synth_koikoi(22050);
        loaded = true;
      }
      xSemaphoreGive(load_lock());
    }

  public:

    void sound_cursor()          { send(Command::PlayCursorSFX); }
    void sound_countdown()       { send(Command::PlayCountdownSFX); }
    void sound_hard_drop()       { send(Command::PlayHardDropSFX); }
    void sound_hold()            { send(Command::PlayHoldSFX); }
    void sound_clear_lines_123() { send(Command::PlayClearLines123SFX); }
    void sound_tetris()          { send(Command::PlayTetrisSFX); }
    void sound_pause()           { send(Command::PlayPauseSFX); }
    void sound_resume()          { send(Command::PlayResumeSFX); }
    void sound_cancel()          { send(Command::PlayCancelSFX); }
    void sound_success()         { send(Command::PlaySuccessSFX); }
    void sound_fail()            { send(Command::PlayFailSFX); }
    void sound_yaku()            { send(Command::PlayYakuSFX); }     // KOIKOI: a yaku made
    void sound_koikoi()          { send(Command::PlayKoikoiSFX); }   // ... koikoi called
    void start_bgm()             { send(Command::StartBGM); }
    void stop_bgm()              { send(Command::StopBGM); }

  private:
    audio::Audio& audio;
    QueueHandle_t queue = nullptr;
    Voice voices[4] = {};

    File bgm;
    bool want_bgm = false;
    int16_t bgm_chunk[audio::Audio::kFrames];
    const int fade_ms = 150;
    float fade_step = 0.0f;
    float fade = 0.0f;

    static inline SFX cursor, countdown, hard_drop, hold, clear_lines_123, tetris;
    static inline SFX pause, resume, cancel, success, fail;
    static inline SFX yaku, koikoi;   // synthesized, not from files

    // KOIKOI's two: a yaku, a run of bell notes up the yo scale (D E G A D)
    // ringing into a chord; koikoi, two wooden clacks.
    static void synth_koikoi(int rate) {
      if (yaku.alloc(rate * 3 / 2)) {
        static const float kNotes[5] = {587.3f, 659.3f, 784.0f, 880.0f, 1174.7f};
        for (int i = 0; i < 5; i++) yaku.bell(i * 0.085f, kNotes[i], 3200, i == 4 ? 0.32f : 0.16f, rate);
        yaku.bell(0.425f, 880.0f, 1800, 0.3f, rate);
        yaku.bell(0.425f, 587.3f, 1800, 0.3f, rate);
      }
      yaku.normalize(22000);
      if (koikoi.alloc(rate * 8 / 10)) {
        for (int k = 0; k < 2; k++) {
          koikoi.bell(k * 0.17f, 1046.5f, 7000, 0.07f, rate);
          koikoi.bell(k * 0.17f, 1568.0f, 3500, 0.05f, rate);
        }
      }
      koikoi.normalize(22000);
    }

    static void fill_trampoline(void* ctx, int16_t* buf, int frames) {
      static_cast<Sound*>(ctx)->fill(buf, frames);
    }

    void fill(int16_t* buf, int frames) {
      Command c;
      while (xQueueReceive(queue, &c, 0) == pdTRUE) {
        switch (c.type) {
          case Command::PlayCursorSFX:        enqueue_voice(cursor); break;
          case Command::PlayCountdownSFX:     enqueue_voice(countdown); break;
          case Command::PlayHardDropSFX:      enqueue_voice(hard_drop); break;
          case Command::PlayHoldSFX:          enqueue_voice(hold); break;
          case Command::PlayClearLines123SFX: enqueue_voice(clear_lines_123); break;
          case Command::PlayTetrisSFX:        enqueue_voice(tetris); break;
          case Command::PlayPauseSFX:         enqueue_voice(pause); break;
          case Command::PlayResumeSFX:        enqueue_voice(resume); break;
          case Command::PlayCancelSFX:        enqueue_voice(cancel); break;
          case Command::PlaySuccessSFX:       enqueue_voice(success); break;
          case Command::PlayFailSFX:          enqueue_voice(fail); break;
          case Command::PlayYakuSFX:          enqueue_voice(yaku); break;
          case Command::PlayKoikoiSFX:        enqueue_voice(koikoi); break;
          case Command::StartBGM: {
            if (bgm) bgm.close();
            bgm = LittleFS.open("/tetris/iwashiro_dokudoku_dog.raw", "r");
            want_bgm = (bool)bgm;
            fade = 0.0f;
            int16_t probe[8] = {0};
            int pn = bgm ? bgm.read((uint8_t*)probe, sizeof(probe)) : -1;
            if (bgm) bgm.seek(0);
            Serial.printf("[bgm] open=%d size=%d read=%d [%d %d %d %d]\n",
                          (int)want_bgm, bgm ? (int)bgm.size() : -1, pn,
                          probe[0], probe[1], probe[2], probe[3]);
            break;
          }
          case Command::StopBGM: want_bgm = false; break;
        }
      }

      if (bgm) {
        int got = bgm.read((uint8_t*)bgm_chunk, sizeof(bgm_chunk)) / 2;
        while (got < frames) {
          bgm.seek(0);
          int n = bgm.read((uint8_t*)(bgm_chunk + got), (frames - got) * 2) / 2;
          if (n <= 0) break;
          got += n;
        }
        for (int i = got; i < frames; i++) bgm_chunk[i] = 0;
      } else {
        memset(bgm_chunk, 0, sizeof(bgm_chunk));
      }

      float fade_target = want_bgm ? 1.0f : 0.0f;
      for (int i = 0; i < frames; i++) {
        if (fade < fade_target)      { fade += fade_step; if (fade > fade_target) fade = fade_target; }
        else if (fade > fade_target) { fade -= fade_step; if (fade < fade_target) fade = fade_target; }

        int32_t acc = (int32_t)(bgm_chunk[i] * fade);

        for (int j = 0; j < 4; j++) {
          Voice& v = voices[j];
          if (!v.pcm) continue;
          acc += v.pcm[v.pos++];
          if (v.pos >= v.len) v.pcm = nullptr;
        }

        if (acc > 32767) acc = 32767;
        if (acc < -32768) acc = -32768;
        buf[i] = (int16_t)acc;
      }

      if (!want_bgm && fade == 0.0f && bgm) bgm.close();
    }

    void send(Command::Type t) { Command c{t}; xQueueSend(queue, &c, 0); }

    void enqueue_voice(SFX& sfx) {
      int pick = -1;
      for (int i = 0; i < 4; i++) {
        if (!voices[i].pcm) { pick = i; break; }
      }
      if (pick < 0) {
        pick = 0;
        for (int i = 1; i < 4; i++)
          if (voices[i].pos > voices[pick].pos) pick = i;
      }
      voices[pick] = {sfx.pcm, sfx.length, 0};
    }
};
