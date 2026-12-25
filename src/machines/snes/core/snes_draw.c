#include "rm_snes_config.h"  /* Retro_Metro: build settings, see that file */
// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: GPL-3.0-or-later

// Retro_Metro: drawing on the other CPU core, as in ../../md/rm_md_render.c.
//
// snes9x draws blocks of lines: all lines since the last block, whenever a
// register is about to change and at the end of the picture. Here the emulator
// queues such a block with what changed since the last one: registers, sprites,
// colours, 256-byte pages of VRAM and the scroll values of its lines. The
// drawing side applies that to its own copies and draws the block. So that it
// doesn't start at the end of the picture only, a block is also cut every
// S9X_DRAW_LINES lines.
//
// Unless told otherwise the emulator waits for the picture at the end of its frame
// (S9xDrawFinish), so it's shown without a frame's delay. With S9xDrawSetLate it
// waits for the one before instead: a frame's delay, but emulating and drawing
// overlap in full. The picture's copy (rm_snes_picture) then belongs to the start
// of the next frame, when the caller is done with the last copy: one buffer does.
// Both cores share the L1 data cache on the ESP32-P4: the ring needs only ordered
// loads and stores.

#include <stddef.h>
#include <string.h>

#include "snes_draw.h"
#include "cpuexec.h"
#include "port_alloc.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#ifndef S9X_DRAW_LINES
#define S9X_DRAW_LINES 32
#endif

#define RING_WORDS (1u << 16)  // 256 KB; a block queues at most 19,000 words
#define RING_MASK (RING_WORDS - 1)
#define PAGE 256
#define PAGES (VRAM_SIZE / PAGE)

enum { CMD_START = 1, CMD_BLOCK, CMD_END, CMD_STATE, CMD_OBJ, CMD_COLORS, CMD_VRAM, CMD_LINES };
#define CMD(type, arg) (((uint32_t)(type) << 24) | (uint32_t)(arg))

// The parts of SPPU the drawing needs besides the sprites: not the palette
// (IPPU.ScreenColors has it converted) and not the raw sprite memory.
#define PART_A 0
#define PART_A_SIZE offsetof(SPPU, CGDATA)
#define PART_B offsetof(SPPU, FirstSprite)
#define PART_B_SIZE (offsetof(SPPU, OBJ) - PART_B)
#define PART_C offsetof(SPPU, OAMPriorityRotation)
#define PART_C_SIZE (offsetof(SPPU, OAMData) - PART_C)
#define PART_D offsetof(SPPU, VTimerEnabled)
#define PART_D_SIZE (sizeof(SPPU) - PART_D)

typedef struct {
	const uint8_t* XB;
	int32_t PreviousLine, CurrentLine;
	bool OBJChanged, Interlace;
	uint8_t Regs[64];  // $2100-$213F
	uint8_t A[PART_A_SIZE], B[PART_B_SIZE], C[PART_C_SIZE], D[PART_D_SIZE];
} state_t;
#define WORDS(type) ((sizeof(type) + 3) / 4)
typedef union {
	state_t s;
	uint32_t w[WORDS(state_t)];
} state_words_t;

typedef struct {
	SLineData line[240];
	SLineMatrixData matrix[240];
	uint32_t ring[RING_WORDS];
} buffers_t;

SPPU* S9xDrawPPU;
InternalPPU* S9xDrawIPPU;
SDrawMemory S9xDrawMemory;

uint8_t S9xVRAMDirty[PAGES];
bool S9xVRAMAnyDirty;

static buffers_t* g_b;
static uint32_t g_head;       // the emulator's
static uint32_t g_published;  // up to here the drawing side may read
static uint32_t g_tail;       // the drawing side's
static uint32_t g_picture, g_picture_before;  // the ring after the last picture's copy, and after the last frame's
static bool g_late, g_want_late;
static bool g_hold;  // late: this frame's picture is queued, its copy waits for S9xDrawNext
#ifdef ESP_PLATFORM
static uint32_t g_sleeping = 1;
static TaskHandle_t g_task;
#endif

// ---- The drawing side --------------------------------------------------------

static uint32_t take(void* dst, uint32_t t, uint32_t words) {
	uint32_t at = t & RING_MASK, n = RING_WORDS - at;
	if (n > words) n = words;
	memcpy(dst, g_b->ring + at, n * 4);
	if (n < words) memcpy((uint32_t*)dst + n, g_b->ring, (words - n) * 4);
	return t + words;
}

// A game that switches to 239 lines gets them at once (S9xSetPPU, $2133).
static void set_height(uint16_t height) {
	if (height == SNES_HEIGHT_EXTENDED && S9xDrawPPU->ScreenHeight != height)
		S9xDrawIPPU->RenderedScreenHeight = S9xDrawIPPU->DoubleHeightPixels ? height << 1 : height;
	S9xDrawPPU->ScreenHeight = height;
}

static uint32_t take_state(uint32_t t) {
	static state_words_t u;
	SPPU* p = S9xDrawPPU;
	bool clip = p->RecomputeClipWindows;
	uint16_t height = p->ScreenHeight;
	t = take(&u, t, WORDS(state_t));
	memcpy((uint8_t*)p + PART_A, u.s.A, PART_A_SIZE);
	memcpy((uint8_t*)p + PART_B, u.s.B, PART_B_SIZE);
	memcpy((uint8_t*)p + PART_C, u.s.C, PART_C_SIZE);
	memcpy((uint8_t*)p + PART_D, u.s.D, PART_D_SIZE);
	if (clip) p->RecomputeClipWindows = true;
	uint16_t now = p->ScreenHeight;
	p->ScreenHeight = height;
	set_height(now);
	memcpy(S9xDrawMemory.FillRAM + 0x2100, u.s.Regs, sizeof(u.s.Regs));
	S9xDrawIPPU->XB = u.s.XB;
	S9xDrawIPPU->PreviousLine = u.s.PreviousLine;
	S9xDrawIPPU->CurrentLine = u.s.CurrentLine;
	S9xDrawIPPU->Interlace = u.s.Interlace;
	if (u.s.OBJChanged) S9xDrawIPPU->OBJChanged = true;
	return t;
}

static uint32_t take_page(uint32_t page, uint32_t t) {
	uint8_t* cached = S9xDrawIPPU->TileCached;  // one table for the 2, 4 and 8-bit tiles
	memset(cached + page * (PAGE >> 4), 0, PAGE >> 4);
	memset(cached + page * (PAGE >> 5), 0, PAGE >> 5);
	memset(cached + page * (PAGE >> 6), 0, PAGE >> 6);
	return take(S9xDrawMemory.VRAM + page * PAGE, t, PAGE / 4);
}

static uint32_t take_lines(uint32_t arg, uint32_t t) {
	static SLineData line[S9X_DRAW_LINES > 0 ? S9X_DRAW_LINES : 1];
	static SLineMatrixData matrix[S9X_DRAW_LINES > 0 ? S9X_DRAW_LINES : 1];
	uint32_t first = arg & 0xFF, n = (arg >> 8) & 0xFF, m7 = arg >> 16;
	t = take(line, t, n * WORDS(SLineData));
	if (m7) t = take(matrix, t, n * WORDS(SLineMatrixData));
	S9xDrawLines(first, n, line, m7 ? matrix : NULL);
	return t;
}

// `task`: on the drawing task, which has to rest now and then. When a scene takes
// longer to draw than a frame and the emulator doesn't wait for it (S9xDrawSetLate),
// there is always more to draw, and without a rest core 0's idle task never runs:
// the task watchdog restarted the board after 10 s (Secret of Mana).
static void replay(bool task) {
#ifdef ESP_PLATFORM
	static TickType_t rested;
#else
	(void)task;
#endif
	uint32_t t = g_tail, h;
	while (t != (h = __atomic_load_n(&g_published, __ATOMIC_ACQUIRE))) {
		while (t != h) {
			uint32_t cmd = g_b->ring[t++ & RING_MASK], arg = cmd & 0xFFFFFF;
			switch (cmd >> 24) {
				case CMD_STATE: t = take_state(t); break;
				case CMD_OBJ: t = take(S9xDrawPPU->OBJ, t, sizeof(S9xDrawPPU->OBJ) / 4); break;
				case CMD_COLORS: t = take(S9xDrawIPPU->ScreenColors, t, 128); break;
				case CMD_VRAM: t = take_page(arg, t); break;
				case CMD_LINES: t = take_lines(arg, t); break;
				case CMD_START: S9xDrawStart(); break;
				case CMD_BLOCK: S9xDrawBlock(); break;
				case CMD_END:
					set_height((uint16_t)arg);
					S9xDrawEnd();
					rm_snes_picture();
					break;
			}
			__atomic_store_n(&g_tail, t, __ATOMIC_RELEASE);
#ifdef ESP_PLATFORM
			if (task && cmd >> 24 == CMD_END && xTaskGetTickCount() - rested >= pdMS_TO_TICKS(1000)) {
				vTaskDelay(2);
				rested = xTaskGetTickCount();
			}
#endif
		}
	}
}

#ifdef ESP_PLATFORM
static void draw_task(void* arg) {
	(void)arg;
	for (;;) {
		__atomic_store_n(&g_sleeping, 0, __ATOMIC_SEQ_CST);
		replay(true);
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
	if (g_hold || g_published == g_head) return;
	__atomic_store_n(&g_published, g_head, __ATOMIC_SEQ_CST);
#ifdef ESP_PLATFORM
	if (g_task) {
		if (__atomic_load_n(&g_sleeping, __ATOMIC_SEQ_CST)) xTaskNotifyGive(g_task);
		return;
	}
#endif
	replay(false);
}

static void push(int type, uint32_t arg, const void* data, uint32_t words, const void* data2, uint32_t words2) {
	uint32_t need = words + words2 + 1;
	if (RING_WORDS - (g_head - __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE)) < need) {
		g_hold = false;  // rather a torn picture than waiting for ever
		publish();
		while (RING_WORDS - (g_head - __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE)) < need) {
		}
	}
	g_b->ring[g_head++ & RING_MASK] = CMD(type, arg);
	for (int part = 0; part < 2; part++) {
		const uint8_t* src = (const uint8_t*)(part ? data2 : data);  // PPU.OBJ is only 2-byte aligned
		uint32_t left = part ? words2 : words;
		while (left) {
			uint32_t at = g_head & RING_MASK, n = RING_WORDS - at;
			if (n > left) n = left;
			memcpy(g_b->ring + at, src, n * 4);
			g_head += n;
			src += n * 4;
			left -= n;
		}
	}
}

static void push_state(void) {
	static state_words_t u;
	const uint8_t* p = (const uint8_t*)&PPU;
	if (IPPU.OBJChanged) push(CMD_OBJ, 0, PPU.OBJ, sizeof(PPU.OBJ) / 4, NULL, 0);
	if (IPPU.ColorsChanged) push(CMD_COLORS, 0, IPPU.ScreenColors, 128, NULL, 0);
	if (S9xVRAMAnyDirty) {
		S9xVRAMAnyDirty = false;
		for (uint32_t i = 0; i < PAGES; i++) {
			if (!S9xVRAMDirty[i]) continue;
			S9xVRAMDirty[i] = 0;
			push(CMD_VRAM, i, Memory.VRAM + i * PAGE, PAGE / 4, NULL, 0);
		}
	}
	u.s.XB = IPPU.XB;
	u.s.PreviousLine = IPPU.PreviousLine;
	u.s.CurrentLine = IPPU.CurrentLine;
	u.s.OBJChanged = IPPU.OBJChanged;
	u.s.Interlace = IPPU.Interlace;
	memcpy(u.s.Regs, Memory.FillRAM + 0x2100, sizeof(u.s.Regs));
	memcpy(u.s.A, p + PART_A, PART_A_SIZE);
	memcpy(u.s.B, p + PART_B, PART_B_SIZE);
	memcpy(u.s.C, p + PART_C, PART_C_SIZE);
	memcpy(u.s.D, p + PART_D, PART_D_SIZE);
	push(CMD_STATE, 0, &u, WORDS(state_t), NULL, 0);
	IPPU.OBJChanged = false;
	IPPU.ColorsChanged = false;
	PPU.RecomputeClipWindows = false;
}

// ---- $213E's range and time over -----------------------------------------------
//
// More than 32 sprites or 34 tiles on a line so far in this picture. Worked out
// without S9xSetupOBJ's lists, which are the drawing side's: only when a game
// changes the sprites during the picture, and when it reads the flags. After the
// picture they still are those of the sprites it was drawn with; games have often
// written the next one's by then.
static struct {
	SOBJ OBJ[128];
	uint8_t FirstSprite, OBJSizeSelect;
	bool Rotate;
	bool any;       // the sprites above are this picture's, from line `from` on
	int32_t from;
	uint8_t flags;  // of the lines before
} g_sprites;

static uint8_t sprite_flags(int32_t from, int32_t to) {
	static const uint8_t Sizes[8][4] = {{8, 8, 16, 16},   {8, 8, 32, 32},   {8, 8, 64, 64},   {16, 16, 32, 32},
	                                    {16, 16, 64, 64}, {32, 32, 64, 64}, {16, 32, 32, 64}, {16, 32, 32, 32}};
	const uint8_t* size = Sizes[g_sprites.OBJSizeSelect & 7];
	uint8_t n[SNES_HEIGHT_EXTENDED] = {0}, flags = 0;
	int16_t tiles[SNES_HEIGHT_EXTENDED];
	if (to > SNES_HEIGHT_EXTENDED) to = SNES_HEIGHT_EXTENDED;
	if (g_sprites.Rotate && to - from > 1) {  // each line starts with another sprite
		for (; from < to; from++) flags |= sprite_flags(from, from + 1);
		return flags;
	}
	for (int32_t y = from; y < to; y++) tiles[y] = SNES_SPRITE_TILE_PER_LINE;
	int32_t first = g_sprites.FirstSprite + (g_sprites.Rotate ? from : 0);
	for (int32_t i = 0; i < 128; i++) {
		const SOBJ* o = &g_sprites.OBJ[(first + i) & 0x7F];
		int32_t w = size[o->Size ? 2 : 0], h = size[o->Size ? 3 : 1], x = o->HPos == -256 ? 256 : o->HPos;
		if (x <= -w || x > 256) continue;
		int32_t t = x < 0 ? (w + x + 7) >> 3 : x + w >= 257 ? (257 - x + 7) >> 3 : w >> 3;
		// Below line 255 a sprite goes on at the top.
		for (int32_t top = (o->VPos & 0xFF) - 256; top < to; top += 256) {
			int32_t y = top < from ? from : top, end = top + h < to ? top + h : to;
			for (; y < end; y++) {
				if (n[y] == 32) flags |= 0x40;
				else {
					n[y]++;
					if ((tiles[y] -= t) < 0) flags |= 0x80;
				}
			}
		}
	}
	return flags;
}

static void keep_sprites(int32_t from) {
	memcpy(g_sprites.OBJ, PPU.OBJ, sizeof(g_sprites.OBJ));
	g_sprites.FirstSprite = PPU.FirstSprite;
	g_sprites.OBJSizeSelect = PPU.OBJSizeSelect;
	g_sprites.Rotate = PPU.OAMPriorityRotation && (PPU.OAMFlip & PPU.OAMAddr & 1);
	g_sprites.from = from;
	g_sprites.any = true;
}

uint8_t S9xSpriteFlags(void) {
	int32_t lines = CPU.V_Counter - FIRST_VISIBLE_LINE;  // done so far
	if (lines <= 0) return 0;  // a new frame: what's kept is the last picture's
	if (lines > PPU.ScreenHeight) lines = PPU.ScreenHeight;
	else if (!IPPU.RenderThisFrame) keep_sprites(0);  // no blocks: the sprites now
	return g_sprites.any ? g_sprites.flags | sprite_flags(g_sprites.from, lines) : 0;
}

void S9xStartScreenRefresh(void) {
	g_sprites.any = false;
	g_sprites.flags = 0;
	if (IPPU.RenderThisFrame) {
		IPPU.PreviousLine = IPPU.CurrentLine = 0;
		if (PPU.BGMode == 5 || PPU.BGMode == 6) IPPU.Interlace = (Memory.FillRAM[0x2133] & 1);
		push_state();
		push(CMD_START, 0, NULL, 0, NULL, 0);
	}
	if (++IPPU.FrameCount == (uint32_t)Memory.ROMFramesPerSecond) IPPU.FrameCount = 0;
}

void RenderLine(uint8_t C) {
	/* Retro_Metro: nothing in a frame that isn't drawn. This sorted every
    * sprite onto its lines again each scanline the sprites changed, only to
    * keep the range/time-over flags current, and Super Mario Kart changes them
    * every line: 38% of the CPU in a race (DEVNOTES #67). The flags are worked
    * out when a game reads them ($213E, snes_ppu.c). */
	if (!IPPU.RenderThisFrame) return;
	SLineData* l = &g_b->line[C];
	for (int i = 0; i < 2; i++) {
		l->BG[i].VOffset = PPU.BG[i].VOffset + 1;
		l->BG[i].HOffset = PPU.BG[i].HOffset;
	}
	if (PPU.BGMode == 7) {
		SLineMatrixData* p = &g_b->matrix[C];
		p->MatrixA = PPU.MatrixA;
		p->MatrixB = PPU.MatrixB;
		p->MatrixC = PPU.MatrixC;
		p->MatrixD = PPU.MatrixD;
		p->CentreX = PPU.CentreX;
		p->CentreY = PPU.CentreY;
	} else if (Settings.StarfoxHack && PPU.BG[2].VOffset == 0 && PPU.BG[2].HOffset == 0xe000) {
		l->BG[2].VOffset = 0xe1;
		l->BG[2].HOffset = 0;
	} else {
		for (int i = 2; i < 4; i++) {
			l->BG[i].VOffset = PPU.BG[i].VOffset + 1;
			l->BG[i].HOffset = PPU.BG[i].HOffset;
		}
	}
	IPPU.CurrentLine = C + 1;
	if (S9X_DRAW_LINES && IPPU.CurrentLine - IPPU.PreviousLine >= S9X_DRAW_LINES) S9xUpdateScreen();
}

// Queues the lines since the last block. FLUSH_REDRAW calls this before a
// register changes.
void S9xUpdateScreen(void) {
	const uint32_t step = S9X_DRAW_LINES ? S9X_DRAW_LINES : 1;
	for (uint32_t y = IPPU.PreviousLine; y < (uint32_t)IPPU.CurrentLine; y += step) {
		uint32_t n = IPPU.CurrentLine - y;
		if (n > step) n = step;
		bool m7 = PPU.BGMode == 7;
		push(CMD_LINES, y | (n << 8) | (m7 << 16), &g_b->line[y], n * WORDS(SLineData), &g_b->matrix[y],
		     m7 ? n * WORDS(SLineMatrixData) : 0);
	}
	if (!g_sprites.any) keep_sprites(IPPU.PreviousLine);
	else if (IPPU.OBJChanged) {
		g_sprites.flags |= sprite_flags(g_sprites.from, IPPU.PreviousLine);
		keep_sprites(IPPU.PreviousLine);
	}
	push_state();
	push(CMD_BLOCK, 0, NULL, 0, NULL, 0);
	IPPU.PreviousLine = IPPU.CurrentLine;
	publish();
}

void S9xEndScreenRefresh(void) {
	if (!IPPU.RenderThisFrame) keep_sprites(0);
	if (IPPU.RenderThisFrame) {
		FLUSH_REDRAW();
		push(CMD_END, PPU.ScreenHeight, NULL, 0, NULL, 0);
		g_picture = g_head;
		// A long DMA can take the frame on into the next picture (Pilotwings):
		// its lines mustn't be published either.
		if (g_late) g_hold = true;
		else publish();
	}
	if (CPU.SRAMModified) CPU.SRAMModified = false;
}

static void wait_for(uint32_t at) {
	while ((int32_t)(__atomic_load_n(&g_tail, __ATOMIC_ACQUIRE) - at) < 0) {
	}
}

void S9xDrawSetLate(bool late) {
	g_want_late = late;
}

void S9xDrawNext(void) {
	g_hold = false;
	publish();
	g_late = g_want_late;
	g_picture_before = g_picture;
}

void S9xDrawFinish(void) {
	if (g_late) wait_for(g_picture_before);
	else S9xDrawSync();
}

void S9xDrawSync(void) {
	if (!g_b) return;
	g_hold = false;
	publish();
	wait_for(g_head);
}

// All of VRAM is new: after a reset or a loaded state.
void S9xVRAMAllDirty(void) {
	memset(S9xVRAMDirty, 1, sizeof(S9xVRAMDirty));
	S9xVRAMAnyDirty = true;
}

bool S9xDrawOpen(void) {
	S9xDrawClose();
	S9xDrawPPU = (SPPU*)port_alloc_sram(sizeof(SPPU));
	S9xDrawIPPU = (InternalPPU*)port_alloc_sram(sizeof(InternalPPU));
	if (S9xDrawIPPU) S9xDrawIPPU->ScreenColors = NULL;  // S9xDrawClose frees it
	S9xDrawMemory.FillRAM = (uint8_t*)port_alloc_psram(0x2140);
	S9xDrawMemory.VRAM = (uint8_t*)port_alloc_psram(VRAM_SIZE);
	g_b = (buffers_t*)port_alloc_psram(sizeof(buffers_t));
	uint16_t* colors = (uint16_t*)port_alloc_psram(256 * sizeof(uint16_t));
	if (!S9xDrawPPU || !S9xDrawIPPU || !S9xDrawMemory.FillRAM || !S9xDrawMemory.VRAM || !g_b || !colors) {
		port_alloc_free(colors);
		S9xDrawClose();
		return false;
	}
	*S9xDrawPPU = PPU;
	*S9xDrawIPPU = IPPU;  // with the tile cache and the direct colours, which only the drawing uses
	S9xDrawIPPU->ScreenColors = colors;
	memset(S9xDrawMemory.FillRAM, 0, 0x2140);
	memset(S9xDrawMemory.VRAM, 0, VRAM_SIZE);
	memset(g_b, 0, sizeof(*g_b));
	// The ring goes on where the last game left it, empty: the task may still be
	// looking at the counters.
	g_picture = g_picture_before = g_head;
	g_hold = false;
	IPPU.ColorsChanged = IPPU.OBJChanged = true;
	S9xVRAMAllDirty();
#ifdef ESP_PLATFORM
	// Below the presenter (RetroMetro/main.cpp), like md_render.
	if (!g_task && xTaskCreatePinnedToCore(draw_task, "snes_draw", 6144, NULL, 3, &g_task, 0) != pdPASS)
		g_task = NULL;  // the emulator's core draws
#endif
	return true;
}

void S9xDrawClose(void) {
	S9xDrawSync();
	if (S9xDrawIPPU) port_alloc_free(S9xDrawIPPU->ScreenColors);
	port_alloc_free(S9xDrawPPU);
	port_alloc_free(S9xDrawIPPU);
	port_alloc_free(S9xDrawMemory.FillRAM);
	port_alloc_free(S9xDrawMemory.VRAM);
	port_alloc_free(g_b);
	S9xDrawPPU = NULL;
	S9xDrawIPPU = NULL;
	S9xDrawMemory.FillRAM = S9xDrawMemory.VRAM = NULL;
	g_b = NULL;
}
