/* Copyright (c) 2013-2020 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include <stdlib.h>

#include "esp_heap_caps.h"

#include <mgba-util/memory.h>

void* anonymousMemoryMap(size_t size) {
	// Align to cache line (64 bytes on ESP32-S31) so frequent emulator memory
	// access doesn't cross cache lines for hot regions like IWRAM / EWRAM.
	const size_t alignment = 64;
	void* memory = NULL;
	if (size <= 1024 * 1024) {
		// Retro_Metro: only try internal SRAM when it can actually fit. A
		// failed heap_caps alloc aborts the boot while
		// HEAP_ABORT_WHEN_ALLOCATION_FAILS is on, which would kill the
		// PSRAM fallback below (e.g. the 96 KiB video buffer can never fit
		// the ~64 KiB free internal heap anyway).
		// MALLOC_CAP_DMA keeps it out of the P4's LP SRAM, which is in the
		// internal heap too but slower for the CPU than cached PSRAM.
		const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
		if (heap_caps_get_largest_free_block(caps) >= size + 2 * alignment) {
			memory = heap_caps_aligned_calloc(alignment, 1, size, caps);
		}
	}
	if (!memory) {
		memory = heap_caps_aligned_calloc(alignment, 1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	}
	if (!memory) {
		memory = heap_caps_aligned_calloc(alignment, 1, size, MALLOC_CAP_8BIT);
	}
	if (!memory) {
		memory = calloc(1, size);
	}
	return memory;
}

void mappedMemoryFree(void* memory, size_t size) {
	UNUSED(size);
	free(memory);
}
