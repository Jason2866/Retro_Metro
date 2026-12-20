// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "video/rm_fps_overlay.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif
#include <string.h>

namespace {

// A 5x7 font, only the characters the label uses. Each row is 5 bits, the
// leftmost pixel in bit 4.
struct Glyph {
	char c;
	uint8_t rows[7];
};
const Glyph FONT[] = {
	{'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}}, {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
	{'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}}, {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
	{'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}}, {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
	{'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}}, {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
	{'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}}, {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
	{'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
	{'D', {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}}, {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
	{'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}}, {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
	{'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}}, {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
	{'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}}, {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
};

const int SCALE = 3;                // 21-pixel-high letters, readable across a room on 1280x720
const int CELL = 6 * SCALE;         // a 5-pixel letter and a 1-pixel gap
const int PAD = 2 * SCALE;
const int CHARS = 22;               // "GAME 000 DISPLAYED 000"
const int W = CHARS * CELL + 2 * PAD - SCALE;  // no gap after the last letter
const int H = 7 * SCALE + 2 * PAD;
const uint16_t INK = 0xFFFF, PAPER = 0x0000;

uint16_t* g_img = nullptr;
volatile uint32_t g_emulated, g_shown;  // in the current second
uint32_t g_window_start, g_last_call;
bool g_have;  // g_img holds a full second's label

const Glyph* find(char c) {
	for (const Glyph& g : FONT)
		if (g.c == c) return &g;
	return nullptr;  // a space
}

void render(const char* text) {
	if (!g_img) {
#ifdef ESP_PLATFORM
		g_img = (uint16_t*)heap_caps_aligned_calloc(128, 1, sizeof(uint16_t) * W * H, MALLOC_CAP_SPIRAM);
#else
		g_img = (uint16_t*)calloc(W * H, sizeof(uint16_t));
#endif
		if (!g_img) return;
	}
	for (int i = 0; i < W * H; i++) g_img[i] = PAPER;
	int x0 = PAD;
	for (const char* p = text; *p && x0 + 5 * SCALE <= W; p++, x0 += CELL) {
		const Glyph* g = find(*p);
		if (!g) continue;
		for (int row = 0; row < 7; row++)
			for (int col = 0; col < 5; col++) {
				if (!(g->rows[row] & (0x10 >> col))) continue;
				for (int dy = 0; dy < SCALE; dy++) {
					uint16_t* px = &g_img[(PAD + row * SCALE + dy) * W + x0 + col * SCALE];
					for (int dx = 0; dx < SCALE; dx++) px[dx] = INK;
				}
			}
	}
}

}  // namespace

void rm_fps_emulated(void) {
	g_emulated = g_emulated + 1;
}
void rm_fps_shown(void) {
	g_shown = g_shown + 1;
}

const uint16_t* rm_fps_image(uint32_t now, uint16_t* w, uint16_t* h) {
	// Paused (the in-game menu) or just started: count a fresh second.
	if (!g_window_start || now - g_last_call > 1500) {
		g_window_start = now;
		g_emulated = 0;
		g_shown = 0;
		g_have = false;
	}
	g_last_call = now;
	uint32_t elapsed = now - g_window_start;
	if (elapsed >= 1000) {
		unsigned game = (unsigned)((g_emulated * 1000u + elapsed / 2) / elapsed);
		unsigned shown = (unsigned)((g_shown * 1000u + elapsed / 2) / elapsed);
		char text[CHARS + 8];
		snprintf(text, sizeof text, "GAME %u DISPLAYED %u", game > 999 ? 999 : game, shown > 999 ? 999 : shown);
		render(text);
		g_have = true;
		g_window_start = now;
		g_emulated = 0;
		g_shown = 0;
	}
	if (!g_have || !g_img) return nullptr;
	*w = W;
	*h = H;
	return g_img;
}
