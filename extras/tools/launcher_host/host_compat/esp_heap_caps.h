// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#ifndef LAUNCHER_HOST_ESP_HEAP_CAPS_H
#define LAUNCHER_HOST_ESP_HEAP_CAPS_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// The desktop preview has a single general-purpose heap, so ESP32 memory
// capability flags don't affect allocation.
#define MALLOC_CAP_INTERNAL 0x01u
#define MALLOC_CAP_SPIRAM   0x02u
#define MALLOC_CAP_8BIT     0x04u
#define MALLOC_CAP_DMA      0x08u

static inline void *heap_caps_malloc(size_t size, uint32_t caps) {
  (void)caps;
  return malloc(size);
}

static inline void *heap_caps_calloc(size_t count, size_t size, uint32_t caps) {
  (void)caps;
  return calloc(count, size);
}

// The capabilities to try in turn follow `num`; here the first one always does.
static inline void *heap_caps_malloc_prefer(size_t size, size_t num, ...) {
  (void)num;
  return malloc(size);
}

static inline void *heap_caps_calloc_prefer(size_t count, size_t size, size_t num, ...) {
  (void)num;
  return calloc(count, size);
}

static inline void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps) {
  (void)caps;
  return aligned_alloc(alignment, size);
}

static inline void *heap_caps_aligned_calloc(size_t alignment, size_t count, size_t size,
                                             uint32_t caps) {
  (void)caps;
  if (size && count > SIZE_MAX / size) return NULL;
  size_t bytes = count * size;
  if (bytes > SIZE_MAX - (alignment - 1)) return NULL;
  size_t rounded = (bytes + alignment - 1) / alignment * alignment;
  void *memory = aligned_alloc(alignment, rounded);
  if (memory) memset(memory, 0, bytes);
  return memory;
}

static inline void heap_caps_free(void *memory) { free(memory); }

// Plenty: anything fits.
static inline size_t heap_caps_get_largest_free_block(uint32_t caps) {
  (void)caps;
  return (size_t)1 << 30;
}

#endif  // LAUNCHER_HOST_ESP_HEAP_CAPS_H
