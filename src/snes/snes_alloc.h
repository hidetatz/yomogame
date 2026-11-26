#ifndef SNES_ALLOC_H
#define SNES_ALLOC_H

#include <stdlib.h>

// Where the core's buffers go. On the device, FAST is internal RAM (state the
// emulation touches constantly) and SLOW is PSRAM (frame fields, ROM); on
// the host both are malloc. Builds that define SNES_DEVICE_ALLOC provide
// snes_alloc_fast/slow themselves.
#ifdef SNES_DEVICE_ALLOC
void* snes_alloc_fast(size_t n);
void* snes_alloc_slow(size_t n);
#define SNES_ALLOC_FAST(n) snes_alloc_fast(n)
#define SNES_ALLOC_SLOW(n) snes_alloc_slow(n)
// Functions on the emulation's hot path. On the device they go to IRAM so
// they don't compete for the flash instruction cache.
#ifndef SNES_HOT
#if defined(SNES_DEVICE_ALLOC) && defined(ESP_PLATFORM)
#include "esp_attr.h"
#define SNES_HOT IRAM_ATTR
#else
#define SNES_HOT
// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

#endif
#endif

// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

#endif
#ifndef SNES_ALLOC_FAST
#define SNES_ALLOC_FAST(n) malloc(n)
// Functions on the emulation's hot path. On the device they go to IRAM so
// they don't compete for the flash instruction cache.
#ifndef SNES_HOT
#if defined(SNES_DEVICE_ALLOC) && defined(ESP_PLATFORM)
#include "esp_attr.h"
#define SNES_HOT IRAM_ATTR
#else
#define SNES_HOT
// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

#endif
#endif

// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

#endif
#ifndef SNES_ALLOC_SLOW
#define SNES_ALLOC_SLOW(n) malloc(n)
// Functions on the emulation's hot path. On the device they go to IRAM so
// they don't compete for the flash instruction cache.
#ifndef SNES_HOT
#if defined(SNES_DEVICE_ALLOC) && defined(ESP_PLATFORM)
#include "esp_attr.h"
#define SNES_HOT IRAM_ATTR
#else
#define SNES_HOT
// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

#endif
#endif

// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

#endif

// Functions on the emulation's hot path. On the device they go to IRAM so
// they don't compete for the flash instruction cache.
#ifndef SNES_HOT
#if defined(SNES_DEVICE_ALLOC) && defined(ESP_PLATFORM)
#include "esp_attr.h"
#define SNES_HOT IRAM_ATTR
#else
#define SNES_HOT
// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

#endif
#endif

// Small functions on the bus path, forced inline in the device's one-unit
// build (src/snesbench/core_prof.c defines SNES_UNITY): every call level
// there can cost a register-window overflow/underflow exception on Xtensa.
// Plain functions elsewhere (separate units on the host).
#ifndef SNES_INLINE
#ifdef SNES_UNITY
#define SNES_INLINE __attribute__((always_inline)) inline
#else
#define SNES_INLINE
#endif
#endif

// Inline everywhere when the compiler agrees (static helpers within a file).
#ifndef SNES_INLINE_ANY
#define SNES_INLINE_ANY __attribute__((always_inline)) inline
#endif

#endif
