// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: GPL-3.0-or-later

// The port layer pico-snesPlus's snes9x expects (port_alloc, S9xInitDisplay,
// S9xReadJoypad and stubs), and the machine around it. Boot sequence, settings
// and the .SAV format follow pico-snesPlus's main.cpp and
// tools/host-harness/harness.c (GPL-3.0), which is why this file is GPL-3.0.

#include "arch/rm_psram.h"
#include "machines/snes/rm_snes.h"
#include "rom/rm_rom_loader.h"  // rm_arena_alloc()

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "machines/snes/core/rm_snes_config.h"
#include "machines/snes/core/snes9x.h"
#include "machines/snes/core/apu.h"
#include "machines/snes/core/cpuexec.h"
#include "machines/snes/core/gfx.h"
#include "machines/snes/core/memmap.h"
#include "machines/snes/core/ppu.h"
#include "machines/snes/core/soundux.h"
#include "machines/snes/core/snes_draw.h"
#include "machines/snes/core/spc7110.h"
#include "machines/snes/core/snapshot.h"

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#endif

// ---- Port layer --------------------------------------------------------------

// Two tiers, as on the RP2350: the hot working set in internal RAM when it
// fits, the rest in PSRAM. On a computer both are malloc. MALLOC_CAP_DMA leaves
// out the 32 KB of LP SRAM, which count as internal but are uncached and far
// slower than PSRAM behind its cache.
void* port_alloc_sram(size_t bytes) {
#if defined(ESP_PLATFORM)
	void* p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
	if (p) return p;
#endif
	return malloc(bytes);
}
void* port_alloc_psram(size_t bytes) {
	void* a = rm_arena_alloc(bytes);  // the game arena first (rm_rom_loader.h)
	if (a) return a;
#if defined(ESP_PLATFORM)
	void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	if (p) return p;
	p = malloc(bytes);
	if (!p)  // a SNES start that fails says why (the board's PSRAM is tight)
		printf("snes: no memory for %u bytes (PSRAM %u KB free, largest block %u KB)\n", (unsigned)bytes,
		       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
		       (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
	return p;
#else
	return malloc(bytes);
#endif
}
void port_alloc_free(void* p) {
	if (!rm_arena_owns(p)) free(p);  // the arena is given back whole, after the game
}

// The full-frame renderer's buffers: 512 x 480 (room for the hi-res and
// interlaced modes; pico-snesPlus sized them 256 x 239 and notes the 512-wide
// layouts overflowed). Screen and sub-screen in one block, and the two Z
// buffers in another, because gfx.c keeps the distance between each pair in
// an int (GFX.Delta). A line of guard space before and after each block: a
// tile clipped at the left edge reads the depth a few pixels before x = 0,
// which on the first line is before the buffer (found by AddressSanitizer in
// 7 of 19 games).
#define FB_W 512
#define FB_H 480
static uint8_t *g_screens, *g_zbufs;

bool S9xInitDisplay(void) {
	const size_t pitch = FB_W * 2, zpitch = FB_W;
	g_screens = (uint8_t*)port_alloc_psram(pitch * (FB_H * 2 + 2));
	g_zbufs = (uint8_t*)port_alloc_psram(zpitch * (FB_H * 2 + 2));
	if (!g_screens || !g_zbufs) return false;
	memset(g_screens, 0, pitch * (FB_H * 2 + 2));
	memset(g_zbufs, 0, zpitch * (FB_H * 2 + 2));
	GFX.Pitch = (uint32_t)pitch;
	GFX.ZPitch = (uint32_t)zpitch;
	GFX.Screen = g_screens + pitch;
	GFX.SubScreen = GFX.Screen + pitch * FB_H;
	GFX.ZBuffer = g_zbufs + zpitch;
	GFX.SubZBuffer = GFX.ZBuffer + zpitch * FB_H;
	return true;
}

void S9xDeinitDisplay(void) {
	port_alloc_free(g_screens);
	port_alloc_free(g_zbufs);
	g_screens = g_zbufs = NULL;
	GFX.Screen = GFX.SubScreen = GFX.ZBuffer = GFX.SubZBuffer = NULL;
}

static uint32_t g_pad;
uint32_t S9xReadJoypad(int32_t port) {
	return port == 0 ? (g_pad | 0x80000000u) : 0;
}  // bit 31: connected
bool S9xReadMousePosition(int32_t which, int32_t* x, int32_t* y, uint32_t* buttons) {
	(void)which;
	(void)x;
	(void)y;
	(void)buttons;
	return false;
}
bool S9xReadSuperScopePosition(int32_t* x, int32_t* y, uint32_t* buttons) {
	(void)x;
	(void)y;
	(void)buttons;
	return false;
}
bool JustifierOffscreen(void) {
	return true;
}
void JustifierButtons(uint32_t* b) {
	(void)b;
}
void S9xToggleSoundChannel(int32_t c) {
	(void)c;
}

// ---- Machine -------------------------------------------------------------------

static bool g_running;
static uint8_t* g_rom;
static uint16_t* g_frame;         // RGB565 out, up to FB_W x FB_H
static rm_video_format_t g_fmt;
static char g_save[512];
static uint32_t g_saved_crc;
static uint32_t g_rate;
static double g_due;
static uint64_t g_frames;
static char g_info[64];

uint32_t rm_crc32(uint32_t crc, const void* buf, size_t n);

static void settings_defaults(uint32_t rate) {
	memset(&Settings, 0, sizeof(Settings));
	Settings.CyclesPercentage = 100;
	Settings.H_Max = SNES_CYCLES_PER_SCANLINE;
	Settings.HBlankStart = (256 * Settings.H_Max) / SNES_HCOUNTER_MAX;
	Settings.FrameTimePAL = 20000;
	Settings.FrameTimeNTSC = 16667;
	Settings.ControllerOption = SNES_JOYPAD;
	Settings.SoundPlaybackRate = rate;
	Settings.SoundInputRate = rate;
	Settings.SoundBufferSize = 1024;
	Settings.SoundMixInterval = 0;
	Settings.InterpolatedSound = false;
	Settings.DisableSoundEcho = false;
	Settings.Mute = false;
	Settings.APUEnabled = true;
	Settings.Shutdown = true;
}

// ---- Battery saves: pico-snesPlus's .SAV --------------------------------------
// The battery RAM (Memory.SRAMMask + 1 bytes), and for SPC7110 carts a 32-byte
// trailer after it: "S7RT", version 1, the RTC-4513's 20 bytes at offset 8,
// and a checksum at 28.

#define RTC_TRAILER 32

static uint32_t trailer_sum(const uint8_t* t) {
	uint32_t sum = 0;
	for (int i = 0; i < RTC_TRAILER - 4; i++) sum = (sum << 1) + (sum >> 31) + t[i];
	return sum;
}

static size_t battery_size(void) {
	return Memory.SRAMSize ? (size_t)Memory.SRAMMask + 1 : 0;
}

static void mkdirs_for(const char* file) {
	char p[512];
	snprintf(p, sizeof(p), "%s", file);
	for (char* s = strchr(p + 1, '/'); s; s = strchr(s + 1, '/')) {
		*s = 0;
		mkdir(p, 0755);
		*s = '/';
	}
}

static void load_battery(void) {
	size_t sz = battery_size();
	if (!sz || !g_save[0]) return;
	memset(Memory.SRAM, 0, sz);
	FILE* f = fopen(g_save, "rb");
	if (!f) return;
	size_t got = fread(Memory.SRAM, 1, sz, f);
	(void)got;
	uint8_t t[RTC_TRAILER];
	if (Settings.SPC7110RTC && fread(t, 1, RTC_TRAILER, f) == RTC_TRAILER && !memcmp(t, "S7RT", 4) && t[4] == 1) {
		uint32_t sum = trailer_sum(t);
		if (t[28] == (uint8_t)sum && t[29] == (uint8_t)(sum >> 8) && t[30] == (uint8_t)(sum >> 16) &&
		    t[31] == (uint8_t)(sum >> 24))
			S9xSPC7110RTCImport(t + 8);
	}
	fclose(f);
}

bool rm_snes_save(void) {
	size_t sz = battery_size();
	if (!g_running || !sz || !g_save[0]) return false;
	uint8_t t[RTC_TRAILER];
	uint32_t crc = rm_crc32(0, Memory.SRAM, sz);
	if (Settings.SPC7110RTC) {
		memset(t, 0, sizeof(t));
		memcpy(t, "S7RT", 4);
		t[4] = 1;
		S9xSPC7110RTCExport(t + 8);
		uint32_t sum = trailer_sum(t);
		t[28] = (uint8_t)sum;
		t[29] = (uint8_t)(sum >> 8);
		t[30] = (uint8_t)(sum >> 16);
		t[31] = (uint8_t)(sum >> 24);
		crc = rm_crc32(crc, t, sizeof(t));
	}
	if (crc == g_saved_crc) return false;
	char tmp[520];
	snprintf(tmp, sizeof(tmp), "%s.tmp", g_save);
	mkdirs_for(g_save);
	FILE* f = fopen(tmp, "wb");
	if (!f) return false;
	bool ok = fwrite(Memory.SRAM, 1, sz, f) == sz;
	if (Settings.SPC7110RTC) ok = ok && fwrite(t, 1, sizeof(t), f) == sizeof(t);
	ok = fclose(f) == 0 && ok;
	if (!ok) return remove(tmp), false;
	remove(g_save);  // FAT's rename won't overwrite
	if (rename(tmp, g_save) != 0) return false;
	g_saved_crc = crc;
	return true;
}

// ---- API ---------------------------------------------------------------------------

bool rm_snes_start(uint8_t* rom, size_t size, uint32_t rate, const char* save_path, char* err, size_t cap) {
	if (g_running) rm_snes_stop();
	if (size < 0x8000 || size > 8 * 1024 * 1024) return snprintf(err, cap, "not a SNES ROM"), false;
	if (!g_frame) g_frame = (uint16_t*)port_alloc_psram(FB_W * FB_H * sizeof(uint16_t));
	// The caller's ROM, used in place: a copy needed the ROM's size twice
	// (4 MB games couldn't start on the board). LoadROM skips a copier header
	// by moving the pointer and patches a few games in place; it never grows it.
	g_rom = rom;
	if (!g_frame) return snprintf(err, cap, "out of memory"), false;

	// The order pico-snesPlus uses: APU first (one 64 KB block while the heap is
	// whole), then memory, sound, the playback rate, the ROM, the display.
	settings_defaults(rate);
	if (!S9xInitAPU()) return snprintf(err, cap, "SNES: APU init failed"), false;
	if (!S9xInitMemory()) {
		S9xDeinitAPU();
		return snprintf(err, cap, "SNES: memory init failed"), false;
	}
	if (!S9xInitSound(0, 0)) {
		S9xDeinitAPU();
		S9xDeinitMemory();
		return snprintf(err, cap, "SNES: sound init failed"), false;
	}
	S9xSetPlaybackRate(rate);
	Memory.ROM = g_rom;
	Memory.ROM_AllocSize = size;
	Memory.ROM_Offset = 0;
	Memory.ROMReadOnly = false;
	if (!LoadROM(NULL)) {
		S9xDeinitSound();
		S9xDeinitAPU();
		S9xDeinitMemory();
		return snprintf(err, cap, "not a SNES ROM snes9x can read"), false;
	}
	S9xReset();
	if (!S9xInitDisplay() || !S9xInitGFX()) {
		rm_snes_stop();
		return snprintf(err, cap, "SNES: display init failed"), false;
	}
	snprintf(g_save, sizeof(g_save), "%s", save_path ? save_path : "");
	load_battery();
	g_saved_crc = battery_size() ? rm_crc32(0, Memory.SRAM, battery_size()) : 0;
	g_rate = rate;
	g_due = 0;
	g_frames = 0;
	g_pad = 0;
	g_fmt = (rm_video_format_t){256, 224, 4, 3, 0, 0, 0, 0};
	memset(g_frame, 0, FB_W * FB_H * sizeof(uint16_t));
	g_running = true;
	return true;
}

void rm_snes_stop(void) {
	if (g_running) rm_snes_save();
	g_running = false;
	S9xDeinitGFX();
	S9xDeinitDisplay();
	S9xDeinitSound();
	S9xDeinitAPU();
	S9xDeinitMemory();  // its own buffers; the ROM is the caller's
  // The picture too: kept between games it sat in the middle of the PSRAM
  // the launcher wants back whole (its 4 MB panorama didn't fit after a game).
	port_alloc_free(g_frame);
	g_frame = NULL;
	g_rom = NULL;
	Memory.ROM = NULL;
}

void rm_snes_set_pad(uint32_t bits) {
	g_pad = bits;
}

static bool g_skip_video;
void rm_snes_skip_video(bool skip) {
	g_skip_video = skip;
}

// Called where the core draws (core/snes_draw.c), when a picture is done.
void rm_snes_picture(void) {
	// The picture: 256 or 512 wide, up to 239 lines, doubled when interlaced.
	int w = S9xDrawIPPU->RenderedScreenWidth, h = S9xDrawIPPU->RenderedScreenHeight;
	if (w <= 0 || w > FB_W) w = 256;
	if (h <= 0 || h > FB_H) h = 224;
	const uint16_t* src = (const uint16_t*)GFX.Screen;
	uint32_t ppl = GFX.RealPitch / 2;  // pixels a line in the render buffer
	for (int y = 0; y < h; y++) memcpy(g_frame + y * w, src + y * ppl, (size_t)w * 2);
	// 256 x 224 shows at 4:3 (an 8:7-ish pixel); 512-wide halves the pixel,
	// interlace halves its height, extra lines add height.
	g_fmt.w = (uint16_t)w;
	g_fmt.h = (uint16_t)h;
	int lines = S9xDrawIPPU->Interlace ? h / 2 : h;
	g_fmt.dar_num = 256 * 7;
	g_fmt.dar_den = (uint16_t)(lines * 6);
}

void rm_snes_set_late(bool late) {
	S9xDrawSetLate(late);
}

void rm_snes_run_frame(void) {
	if (!g_running) return;
	S9xDrawNext();
	// Drawing is much of a frame's work here; a frame that won't be shown
	// runs the game without it (the board can't emulate SNES at full speed).
	IPPU.RenderThisFrame = !g_skip_video;
	S9xMainLoop();
	g_frames++;
	if (Settings.SPC7110RTC) S9xSPC7110RTCTick((uint64_t)(g_frames * 1000000.0 / RM_SNES_FPS));
	if (g_skip_video) return;  // g_frame keeps the last picture
	S9xDrawFinish();
}

// After a frame without a picture, the last one may still be on its way here
// (rm_snes_set_late); after a drawn frame S9xDrawFinish has waited.
const uint16_t* rm_snes_frame(void) {
	if (g_skip_video) S9xDrawSync();
	return g_frame;
}
const rm_video_format_t* rm_snes_frame_format(void) {
	if (g_skip_video) S9xDrawSync();
	return &g_fmt;
}

// The frame's share at the output rate (533.0 at 32 kHz), mixed from the
// DSP's state on demand, then stereo to mono.
static RM_PSRAM_ARRAY(int16_t, stereo, 2 * 2048, );  // the DSP's stereo mix (in PSRAM: src/arch/rm_psram.h)

uint32_t rm_snes_audio(int16_t* out, uint32_t cap) {
	g_due += g_rate / RM_SNES_FPS;
	uint32_t n = (uint32_t)g_due;
	g_due -= n;
	if (n > cap) n = cap;
	if (n > 2048) n = 2048;
	if (!g_running) {
		memset(out, 0, n * sizeof(int16_t));
		return n;
	}
	S9xMixSamples(stereo, n * 2);
	for (uint32_t i = 0; i < n; i++) out[i] = (int16_t)(((int32_t)stereo[i * 2] + stereo[i * 2 + 1]) / 2);
	return n;
}

bool rm_snes_has_battery(void) {
	return g_running && battery_size() > 0;
}

// Save states: snes9x's snapshot (core/snes_snapshot.c, from retro-go) holds
// the CPU, PPU, DMA, APU and sound state, the RAMs and a DSP-1, but none of the
// other expansion chips' state (SA-1, Super FX, DSP-2 to 4, S-DD1, SPC7110,
// C4...), so for those carts a state would come back broken: declined instead.
static bool states_supported(void) {
	return !(Settings.SA1 || Settings.SuperFX || Settings.SDD1 || Settings.SPC7110 || Settings.C4 || Settings.OBC1 ||
	         (Settings.DSP1Master && Settings.DSP != 1) || Settings.SRTC);
}

bool rm_snes_state_save(const char* path) {
	if (!g_running || !path || !states_supported()) return false;
	char tmp[520];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	mkdirs_for(path);
	if (!S9xSaveState(tmp)) return remove(tmp), false;
	remove(path);
	return rename(tmp, path) == 0;
}

bool rm_snes_state_load(const char* path) {
	if (!g_running || !path || !states_supported()) return false;
	S9xDrawSync();
	return S9xLoadState(path);
}

void rm_snes_reset(void) {
	if (!g_running) return;
	S9xDrawSync();
	S9xSoftReset();
}

const char* rm_snes_info(void) {
	const char* chip = Settings.SuperFX      ? ", Super FX"
	                   : Settings.SA1        ? ", SA-1"
	                   : Settings.SDD1       ? ", S-DD1"
	                   : Settings.SPC7110    ? ", SPC7110"
	                   : Settings.C4         ? ", C4"
	                   : Settings.OBC1       ? ", OBC1"
	                   : Settings.DSP1Master ? ", DSP-1"
	                                         : "";
	snprintf(g_info, sizeof(g_info), "%s%s%s", Memory.HiROM ? "HiROM" : "LoROM", chip, Settings.PAL ? ", PAL" : "");
	return g_info;
}
