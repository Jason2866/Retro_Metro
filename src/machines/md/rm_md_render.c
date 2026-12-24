// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: GPL-2.0-only

// The emulator queues what changed since the last line (256-byte pieces of
// VRAM, registers, scroll values, the sprite cache) and then the line itself
// into a ring. The drawing side applies it to its copies and draws. The same
// scheme as the GBA core's thread-renderer.c, but the emulator takes the
// picture at the end of its frame, so it's shown without a frame's delay.
//
// The emulator's side converts the picture to RGB565, line by line behind the
// drawing: core 0 also presents the frames and has less time to spare.
//
// Both cores share the L1 data cache on the ESP32-P4, so the ring needs no
// cache maintenance, only ordered loads and stores.

#include "machines/md/rm_md_render.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#undef BIT  // the core has its own
#else
#include <stdlib.h>
#endif

#include "machines/md/core/gwenesis_vdp.h"

// The core's live state (core/gwenesis_vdp_mem.c)
extern unsigned char* VRAM;
extern unsigned char gwenesis_vdp_regs[REG_SIZE];
extern unsigned short VSRAM[VSRAM_MAX_SIZE];
extern unsigned char SAT_CACHE[SAT_CACHE_MAX_SIZE];
extern unsigned short CRAM565[CRAM_MAX_SIZE * 4];
extern int sprite_overflow;  // the status register's

#define RING_WORDS (1u << 15)  // 128 KB; one line queues at most 16,800 words
#define RING_MASK (RING_WORDS - 1)
#define CHUNK_WORDS 64  // 256 bytes
#define REG_WORDS 5     // registers 0-19; the drawing uses 0-18
#define VSRAM_WORDS (sizeof(VSRAM) / 4)
#define SAT_WORDS (SAT_CACHE_MAX_SIZE / 4)
#define PUBLISH_LINES 8  // waking the other core for every line costs more than it gains

enum { CMD_VRAM = 1, CMD_REGS, CMD_VSRAM, CMD_SAT, CMD_LINE };
#define CMD(type, arg) (((uint32_t)(type) << 24) | (uint32_t)(arg))

typedef struct {
	uint32_t ring[RING_WORDS];
	uint32_t vram[VRAM_MAX_SIZE / 4];
	uint32_t sat[SAT_WORDS];
} buffers_t;

static buffers_t* g_b;
static uint32_t g_regs_sent[REG_WORDS], g_vsram_sent[VSRAM_WORDS];

// This frame, set while the drawing side is idle.
static uint8_t* g_index;
static uint16_t* g_out;
static int g_width, g_height;
static uint32_t g_line_end[240];  // the ring position after each line

static uint32_t g_head;       // the emulator's
static uint32_t g_published;  // up to here the drawing side may read
static uint32_t g_tail;       // the drawing side's
#ifdef ESP_PLATFORM
static uint32_t g_sleeping = 1;
static TaskHandle_t g_task;
#endif

// ---- The drawing side --------------------------------------------------------

static uint32_t take(uint32_t* dst, uint32_t t, uint32_t n) {
	for (uint32_t i = 0; i < n; i++, t++) dst[i] = g_b->ring[t & RING_MASK];
	return t;
}

static void replay(void) {
	uint32_t t = g_tail;
	uint32_t h;
	while (t != (h = __atomic_load_n(&g_published, __ATOMIC_ACQUIRE))) {
		while (t != h) {
			uint32_t cmd = g_b->ring[t++ & RING_MASK];
			int arg = cmd & 0xFFFFFF;
			switch (cmd >> 24) {
				case CMD_VRAM: t = take(g_b->vram + arg * CHUNK_WORDS, t, CHUNK_WORDS); break;
				case CMD_REGS: t = take((uint32_t*)vdp_draw_regs, t, REG_WORDS); break;
				case CMD_VSRAM: t = take((uint32_t*)vdp_draw_vsram, t, VSRAM_WORDS); break;
				case CMD_SAT: t = take(g_b->sat, t, SAT_WORDS); break;
				case CMD_LINE: gwenesis_vdp_render_line(arg); break;
			}
			__atomic_store_n(&g_tail, t, __ATOMIC_RELEASE);
		}
	}
}

#ifdef ESP_PLATFORM
static void render_task(void* arg) {
	(void)arg;
	for (;;) {
		__atomic_store_n(&g_sleeping, 0, __ATOMIC_SEQ_CST);
		replay();
		// Published after this store, the emulator sees it and wakes us;
		// published before, the check below sees it.
		__atomic_store_n(&g_sleeping, 1, __ATOMIC_SEQ_CST);
		if (__atomic_load_n(&g_published, __ATOMIC_SEQ_CST) != g_tail) continue;
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
	}
}
#endif

// ---- The emulator's side -------------------------------------------------------

static void publish(void) {
	if (g_published == g_head) return;
	__atomic_store_n(&g_published, g_head, __ATOMIC_SEQ_CST);
#ifdef ESP_PLATFORM
	if (g_task) {
		if (__atomic_load_n(&g_sleeping, __ATOMIC_SEQ_CST)) xTaskNotifyGive(g_task);
		return;
	}
#endif
	replay();
}

static void push(int type, int arg, const void* data, uint32_t words) {
	if (RING_WORDS - (g_head - __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE)) < words + 1) {
		publish();
		while (RING_WORDS - (g_head - __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE)) < words + 1) {
		}
	}
	const uint32_t* src = (const uint32_t*)data;
	uint32_t h = g_head;
	g_b->ring[h++ & RING_MASK] = CMD(type, arg);
	for (uint32_t i = 0; i < words; i++) g_b->ring[h++ & RING_MASK] = src[i];
	g_head = h;
}

bool rm_md_render_open(void) {
	if (!g_b) {
#ifdef ESP_PLATFORM
		g_b = (buffers_t*)heap_caps_calloc(1, sizeof(buffers_t), MALLOC_CAP_SPIRAM);
#else
		g_b = (buffers_t*)calloc(1, sizeof(buffers_t));
#endif
		if (!g_b) return false;
		vdp_draw_vram = (unsigned char*)g_b->vram;
		vdp_draw_sat = (unsigned char*)g_b->sat;
	}
#ifdef ESP_PLATFORM
	// Below the presenter (RetroMetro/main.cpp), which only starts a blit now and
	// then. Above it, this task delayed the frames so that fewer were shown.
	if (!g_task && xTaskCreatePinnedToCore(render_task, "md_render", 4096, NULL, 3, &g_task, 0) != pdPASS)
		g_task = NULL;  // the emulator's core draws
#endif
	return true;
}

// The drawing side is idle here, so its copies are written directly.
void rm_md_render_config(bool draw, uint8_t* index, uint16_t* out, int width, int height) {
	memcpy(vdp_draw_regs, gwenesis_vdp_regs, REG_WORDS * 4);
	memcpy(g_regs_sent, gwenesis_vdp_regs, REG_WORDS * 4);
	gwenesis_vdp_set_buffer((unsigned short*)index);
	gwenesis_vdp_render_config();  // skipped frames too: the status register uses its mode_pal
	if (!draw) return;
	g_index = index;
	g_out = out;
	g_width = width;
	g_height = height;
	if (vdp_vram_any) {
		vdp_vram_any = 0;
		for (int i = 0; i < VRAM_MAX_SIZE / 256; i++) {
			if (!vdp_vram_dirty[i]) continue;
			vdp_vram_dirty[i] = 0;
			memcpy(g_b->vram + i * CHUNK_WORDS, VRAM + i * 256, 256);
		}
	}
	if (vdp_sat_dirty) {
		vdp_sat_dirty = 0;
		memcpy(g_b->sat, SAT_CACHE, sizeof(g_b->sat));
	}
	memcpy(vdp_draw_vsram, VSRAM, sizeof(VSRAM));
	memcpy(g_vsram_sent, VSRAM, sizeof(VSRAM));
}

void rm_md_render_line(int y) {
	if (vdp_vram_any) {
		vdp_vram_any = 0;
		for (int i = 0; i < VRAM_MAX_SIZE / 256; i++) {
			if (!vdp_vram_dirty[i]) continue;
			vdp_vram_dirty[i] = 0;
			push(CMD_VRAM, i, VRAM + i * 256, CHUNK_WORDS);
		}
	}
	if (memcmp(g_regs_sent, gwenesis_vdp_regs, sizeof(g_regs_sent))) {
		memcpy(g_regs_sent, gwenesis_vdp_regs, sizeof(g_regs_sent));
		push(CMD_REGS, 0, g_regs_sent, REG_WORDS);
	}
	if (memcmp(g_vsram_sent, VSRAM, sizeof(g_vsram_sent))) {
		memcpy(g_vsram_sent, VSRAM, sizeof(g_vsram_sent));
		push(CMD_VSRAM, 0, g_vsram_sent, VSRAM_WORDS);
	}
	if (vdp_sat_dirty) {
		vdp_sat_dirty = 0;
		push(CMD_SAT, 0, SAT_CACHE, SAT_WORDS);
	}
	push(CMD_LINE, y, NULL, 0);
	g_line_end[y] = g_head;
	if (y % PUBLISH_LINES == PUBLISH_LINES - 1 || y == g_height - 1) publish();
}

// The whole picture is shown in the palette the frame ends with.
void rm_md_render_finish(void) {
	for (int y = 0; y < g_height; y++) {
		// A 256-wide line in a 320-wide frame clears the end of the line before
		// it, so the next line must be drawn too.
		uint32_t end = g_line_end[y + 1 < g_height ? y + 1 : y];
		while ((int32_t)(__atomic_load_n(&g_tail, __ATOMIC_ACQUIRE) - end) < 0) {
		}
		const uint8_t* in = g_index + y * 320;
		uint16_t* out = g_out + y * g_width;
		for (int x = 0; x < g_width; x++) out[x] = CRAM565[in[x]];
	}
	sprite_overflow = vdp_draw_overflow;
}
