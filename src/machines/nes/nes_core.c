// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Copied from Adafruit_Arcade_Machines (src/machines/nes/nes_core.c, commit
// 4e8d03d). Retro_Metro changes: the allocator include,
// nes_core_shutdown() so one game can follow another, and save states.

// See nes_core.h. The frame loop below is nofrendo's nes_emulate() (core/
// nes/nes.c) split at the scanline, through nofrendo's public functions;
// keep the two in step if the core is re-vendored.
#include "nes_core.h"

#include <string.h>
#include <stdlib.h>

#ifdef ESP_PLATFORM
// Before the core headers: utils.h defines an empty IRAM_ATTR otherwise,
// which esp_attr.h would then redefine.
#include "esp_heap_caps.h"
#endif
#include "core/nofrendo.h"
#include "core/nes/state.h"
// Retro_Metro: on-chip RAM for the frame buffers (the CPU touches them
// every pixel), PSRAM otherwise. (Arcade Machines used its memory HAL.)
#ifdef ESP_PLATFORM
static void* hal_mem_fast_alloc(size_t n) {
	void* p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
	return p ? p : malloc(n);
}
#else
#define hal_mem_fast_alloc malloc
#endif

_Static_assert(NES_ROW_PITCH == NES_SCREEN_PITCH && NES_ROW_OFFSET == NES_SCREEN_OVERDRAW,
               "nes_core.h's row layout must match nofrendo's");

// nofrendo's frame buffer layout: 8 + 256 + 8 bytes a row (NES_SCREEN_*).
// Two of them, 130 KB: heap, not static (more than the Feather ESP32's
// whole usable DRAM; hal/arcade_hal_memory.h).
#define FRAME_BYTES (NES_SCREEN_PITCH * NES_SCREEN_HEIGHT)
static uint8_t* g_buf[2];
static uint8_t g_back = 0;

static nes_t* g_nes;
static uint16_t* g_pal[NES_PALETTE_COUNT];

bool nes_core_reserve_buffers(void) {
	for (int i = 0; i < 2; i++)
		if (!g_buf[i]) g_buf[i] = (uint8_t*)hal_mem_fast_alloc(FRAME_BYTES);
	return g_buf[0] && g_buf[1];
}

// The console's RESET button: a soft reset, so cartridge (battery) RAM survives.
void nes_core_reset(void) {
	if (g_nes) nes_reset(false);
}

int nes_core_state_save(const char* path) {
	return g_nes ? state_save(path) : -1;
}
int nes_core_state_load(const char* path) {
	return g_nes ? state_load(path) : -1;
}

void nes_core_shutdown(void) {
	if (g_nes) nes_shutdown();  // frees nofrendo's own allocations, not the ROM
	g_nes = NULL;
}

nes_core_status_t nes_core_init(uint8_t* rom, uint32_t size, uint32_t sample_rate) {
	if (!nes_core_reserve_buffers()) return NES_CORE_NO_MEMORY;
	nes_core_shutdown();  // Retro_Metro runs one game after another
	g_nes = nes_init(SYS_NES_NTSC, (int)sample_rate, false, NULL);
	if (!g_nes) return NES_CORE_NO_MEMORY;
	rom_t* cart = rom_loadmem(rom, size);
	if (!cart) return NES_CORE_BAD_ROM;
	if (nes_insertcart(cart) != 0) return NES_CORE_UNSUPPORTED;
	memset(g_buf[0], 0, FRAME_BYTES);
	memset(g_buf[1], 0, FRAME_BYTES);
	g_back = 0;
	return NES_CORE_OK;
}

int nes_core_mapper_number(void) {
	return g_nes && g_nes->mapper ? g_nes->mapper->number : -1;
}
const char* nes_core_mapper_name(void) {
	return g_nes && g_nes->mapper ? g_nes->mapper->name : "?";
}

void nes_core_set_pad(uint8_t bits) {
	input_update(0, bits);
}

static bool g_draw = true;
void nes_core_set_draw(bool draw) {
	g_draw = draw;
}

void nes_core_frame_begin(void) {
	// nes_reset() clears the buffer pointer (it is set every frame, as
	// retro-go does), and the frame is drawn into the back buffer.
	nes_setvidbuf(g_buf[g_back]);
}

// One pass of nes_emulate()'s loop: one scanline of CPU time, its PPU line,
// the vblank NMI at line 241, the mapper's hblank hook, and the APU's frame
// counter. Returns true after the frame's last line.
bool nes_core_step_line(void) {
	nes_t* n = g_nes;
	if (n->scanline >= n->scanlines_per_frame) n->scanline = 0;

	// "Running a little bit ahead seems to fix both Battletoads games" --
	// nofrendo's own comment on the 86 - 12 split.
	int elapsed = nes6502_execute(86 - 12);
	// draw_flag false still runs the PPU's line (scroll, sprite 0 hit,
	// sprite overflow); it only skips writing pixels, as nes_emulate(false).
	ppu_renderline(n->vidbuf, n->scanline, g_draw && n->vidbuf != NULL);

	if (n->scanline == 241) {
		elapsed += nes6502_execute(6);
		if (n->ppu->ctrl0 & PPU_CTRL0F_NMI) nes6502_nmi();
		if (n->mapper->vblank) n->mapper->vblank(n);
	}
	if (n->mapper->hblank) {
		elapsed += nes6502_execute(86 - elapsed);
		n->mapper->hblank(n);
	}
	n->cycles += n->cycles_per_scanline;
	elapsed += nes6502_execute(n->cycles - elapsed);
	apu_fc_advance(elapsed);
	n->cycles -= elapsed;

	ppu_endline();
	if (++n->scanline < n->scanlines_per_frame) return false;
	n->scanline = 0;
	return true;
}

const uint8_t* nes_core_front_base(void) {
	return g_buf[g_back ^ 1u];
}

const uint8_t* nes_core_front_row(uint32_t y) {
	return NES_SCREEN_GETPTR(g_buf[g_back ^ 1u], 0, y);
}

void nes_core_swap(void) {
	g_back ^= 1u;
}

// apu_emulate() is apu_process(apu.buffer, samples_per_frame, stereo);
// this is the same call, into the caller's buffer, in pieces.
uint32_t nes_core_audio_samples_per_frame(void) {
	const uint32_t n = (uint32_t)g_nes->apu->samples_per_frame;
	return n > NES_APU_MAX_SAMPLES ? NES_APU_MAX_SAMPLES : n;
}

void nes_core_audio_render(int16_t* out, uint32_t n) {
	apu_process(out, n, false);
}

uint32_t nes_core_palette_count(void) {
	return NES_PALETTE_COUNT;
}

const char* nes_core_palette_name(uint32_t n) {
	static const char* const kNames[NES_PALETTE_COUNT] = {
		"Nofrendo", "Composite", "NES Classic", "NTSC", "PVM", "Smooth",
	};
	return n < NES_PALETTE_COUNT ? kNames[n] : "?";
}

const char* const* nes_core_palette_keys(void) {
	static const char* const kKeys[NES_PALETTE_COUNT] = {
		"nofrendo", "composite", "nes-classic", "ntsc", "pvm", "smooth",
	};
	return kKeys;
}

const uint16_t* nes_core_palette565(uint32_t n) {
	if (n >= NES_PALETTE_COUNT) return NULL;
	if (!g_pal[n]) g_pal[n] = (uint16_t*)nofrendo_buildpalette((nespal_t)n, 16);
	return g_pal[n];
}

bool nes_core_has_battery(void) {
	return g_nes && g_nes->cart && g_nes->cart->battery && g_nes->cart->prg_ram_banks > 0;
}
uint8_t* nes_core_save_ram(void) {
	return nes_core_has_battery() ? g_nes->cart->prg_ram : NULL;
}
uint32_t nes_core_save_size(void) {
	return nes_core_has_battery() ? (uint32_t)g_nes->cart->prg_ram_banks * ROM_PRG_BANK_SIZE : 0;
}
