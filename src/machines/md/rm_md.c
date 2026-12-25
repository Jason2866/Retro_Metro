// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: GPL-2.0-only

// The frame loop follows retro-go's gwenesis/main/main.c (GPL-2.0), which is
// why this file is GPL-2.0.

#include "machines/md/rm_md.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "machines/md/core/gwenesis.h"
#include "machines/md/rm_md_render.h"

#define MD_RATE 53267          // the core's audio rate (YM2612 native)
#define MD_AUDIO_MAX 1200      // a frame's samples at that rate, with room

// ---- What the core expects its host to define ------------------------------

int system_clock;
int scan_line;
int frame_counter;
int16_t gwenesis_sn76489_buffer[MD_AUDIO_MAX];
int sn76489_index;
int sn76489_clock;
int16_t gwenesis_ym2612_buffer[MD_AUDIO_MAX];
int ym2612_index;
int ym2612_clock;

extern unsigned char* VRAM;
extern int zclk;
extern unsigned char gwenesis_vdp_regs[0x20];
extern unsigned short gwenesis_vdp_status;  // a short: retro-go's frontend declares it int and writes past it
extern int screen_width, screen_height;
extern int hint_pending;

static FILE* g_state;
static int g_state_errors;

typedef struct {
	char key[28];
	uint32_t length;
} svar_t;

SaveState* saveGwenesisStateOpenForRead(const char* f) {
	(void)f;
	return (SaveState*)1;
}
SaveState* saveGwenesisStateOpenForWrite(const char* f) {
	(void)f;
	return (SaveState*)1;
}

void saveGwenesisStateGetBuffer(SaveState* s, const char* tag, void* buffer, int length) {
	(void)s;
	long start = ftell(g_state);
	bool wrapped = false;
	svar_t v;
	while (!wrapped || ftell(g_state) < start) {  // usually in order: search on from here, then from the top
		if (fread(&v, sizeof(v), 1, g_state) != 1) {
			if (wrapped) break;
			fseek(g_state, 0, SEEK_SET);
			wrapped = true;
			continue;
		}
		if (!strncmp(v.key, tag, sizeof(v.key))) {
			if (fread(buffer, v.length < (uint32_t)length ? v.length : (uint32_t)length, 1, g_state) != 1)
				g_state_errors++;
			return;
		}
		fseek(g_state, v.length, SEEK_CUR);
	}
	g_state_errors++;
}

void saveGwenesisStateSetBuffer(SaveState* s, const char* tag, void* buffer, int length) {
	(void)s;
	svar_t v = {{0}, (uint32_t)length};
	strncpy(v.key, tag, sizeof(v.key) - 1);
	if (fwrite(&v, sizeof(v), 1, g_state) != 1 || fwrite(buffer, length, 1, g_state) != 1) g_state_errors++;
}

int saveGwenesisStateGet(SaveState* s, const char* tag) {
	int value = 0;
	saveGwenesisStateGetBuffer(s, tag, &value, sizeof(int));
	return value;
}

void saveGwenesisStateSet(SaveState* s, const char* tag, int value) {
	saveGwenesisStateSetBuffer(s, tag, &value, sizeof(int));
}

void gwenesis_io_get_buttons(void) {}

// ---- State -------------------------------------------------------------------

static bool g_running;
static uint8_t* g_index;         // the core draws 8-bit CRAM indexes here, 320 a line
static uint8_t* g_index_alloc;
static uint16_t* g_frame;        // RGB565 out
static rm_video_format_t g_fmt;
static uint8_t g_pad;
static uint32_t g_rate;
static double g_due;
static char g_info[32];

// The 68000's and the Z80's work RAM (core/gwenesis_bus.c; in PSRAM, see
// src/arch/rm_psram.h).
extern unsigned char* M68K_RAM;
extern unsigned char* ZRAM;
// The I/O chip's registers (core/gwenesis_io.c): power-on values in their
// initializer, and no reset, so a game's writes outlived it.
extern unsigned char io_reg[16];
static unsigned char g_io_power_on[16];
static bool g_io_saved;

bool rm_md_start(uint8_t* rom, size_t size, uint32_t rate, const char* save_path, char* err, size_t cap) {
	(void)save_path;
	if (g_running) rm_md_stop();
	if (size < 0x200 || size > 8 * 1024 * 1024) return snprintf(err, cap, "not a Genesis ROM"), false;
	if (!VRAM) VRAM = (unsigned char*)calloc(1, VRAM_MAX_SIZE);
	// 320 x 241 lines, with a half line of room before the first (the H32 mode
	// clears 32 bytes left of each line).
	if (!g_index_alloc) g_index_alloc = (uint8_t*)calloc(1, 320 * 242 + 320);
	if (!g_frame) g_frame = (uint16_t*)calloc(320 * 240, sizeof(uint16_t));
	if (!VRAM || !g_index_alloc || !g_frame || !rm_md_render_open()) return snprintf(err, cap, "out of memory"), false;
	g_index = g_index_alloc + 160;
	load_cartridge(rom, size);  // copies the ROM (64 KB-aligned)
  // A start is a power-on, and the core's reset doesn't clear everything a
  // game can leave behind. Without the I/O registers below, a second start of
  // Space Invaders '91 in one session drew garbage (game_host
  // --restart-test). The work RAM isn't cleared by anything else either.
	memset(M68K_RAM, 0, MAX_RAM_SIZE);
	memset(ZRAM, 0, MAX_Z80_RAM_SIZE);
	if (!g_io_saved) {  // still as the program started: keep them
		memcpy(g_io_power_on, io_reg, sizeof(io_reg));
		g_io_saved = true;
	} else {
		memcpy(io_reg, g_io_power_on, sizeof(io_reg));
	}
	power_on();
	reset_emulation();
	g_rate = rate;
	g_due = 0;
	g_pad = 0;
	for (int i = 0; i < 8; i++) gwenesis_io_pad_release_button(0, i);
	memset(g_frame, 0, 320 * 240 * sizeof(uint16_t));
	// The rendered line buffer too: lines the VDP doesn't draw (display off)
	// keep what's there, and the last game's picture showed through them.
	memset(g_index_alloc, 0, 320 * 242 + 320);
	g_fmt = (rm_video_format_t){320, 224, 4, 3, 0, 0, 0, 0};
	g_running = true;
	return true;
}

void rm_md_stop(void) {
	g_running = false;
}

void rm_md_set_pad(uint8_t bits) {
	if (bits == g_pad) return;
	for (int i = 0; i < 8; i++) {
		if (((bits ^ g_pad) >> i) & 1) {
			if ((bits >> i) & 1) gwenesis_io_pad_press_button(0, i);
			else gwenesis_io_pad_release_button(0, i);
		}
	}
	g_pad = bits;
}

static bool g_skip_video;
void rm_md_skip_video(bool skip) {
	g_skip_video = skip;
}

void rm_md_run_frame(void) {
	if (!g_running) return;
	int lines_per_frame = REG1_PAL ? LINES_PER_FRAME_PAL : LINES_PER_FRAME_NTSC;
	int hint_counter = gwenesis_vdp_regs[10];
	screen_width = REG12_MODE_H40 ? 320 : 256;
	screen_height = REG1_PAL ? 240 : 224;
	const bool draw = !g_skip_video;
	rm_md_render_config(draw, g_index, g_frame, screen_width, screen_height);

	system_clock = 0;
	zclk = 0;
	ym2612_clock = 0;
	ym2612_index = 0;
	sn76489_clock = 0;
	sn76489_index = 0;
	scan_line = 0;

	while (scan_line < lines_per_frame) {
		m68k_run(system_clock + VDP_CYCLES_PER_LINE);
		z80_run(system_clock + VDP_CYCLES_PER_LINE);
		if (GWENESIS_AUDIO_ACCURATE == 0) {
			gwenesis_SN76489_run(system_clock + VDP_CYCLES_PER_LINE);
			ym2612_run(system_clock + VDP_CYCLES_PER_LINE);
		}
		// A frame that won't be shown runs without drawing (rm_machine.h,
		// skip_video): the board emulates some games just short of 60.
		if (draw && scan_line < (int)screen_height) rm_md_render_line(scan_line);
		if (scan_line == 0 || scan_line > (int)screen_height)
			hint_counter = REG10_LINE_COUNTER;  // reloaded on these lines
		if (--hint_counter < 0) {
			if (REG0_LINE_INTERRUPT != 0 && scan_line <= (int)screen_height) {
				hint_pending = 1;
				if ((gwenesis_vdp_status & STATUS_VIRQPENDING) == 0) m68k_update_irq(4);
			}
			hint_counter = REG10_LINE_COUNTER;
		}
		scan_line++;
		if (scan_line == (int)screen_height) {  // vblank begins after the last drawn line
			if (REG1_VBLANK_INTERRUPT != 0) {
				gwenesis_vdp_status |= STATUS_VIRQPENDING;
				m68k_set_irq(6);
			}
			z80_irq_line(1);
		}
		if (scan_line == (int)screen_height + 1) z80_irq_line(0);
		system_clock += VDP_CYCLES_PER_LINE;
	}
	if (GWENESIS_AUDIO_ACCURATE == 1) {  // finish the frame's audio
		gwenesis_SN76489_run(system_clock);
		ym2612_run(system_clock);
	}
	m68k.cycles -= system_clock;
	frame_counter++;
	if (!draw) return;  // g_frame keeps the last picture
	rm_md_render_finish();

	g_fmt.w = (uint16_t)screen_width;
	g_fmt.h = (uint16_t)screen_height;
	// H40 (320) and H32 (256) both fill the width of a 4:3 picture.
	g_fmt.dar_num = 4;
	g_fmt.dar_den = 3;
}

const uint16_t* rm_md_frame(void) {
	return g_frame;
}
const rm_video_format_t* rm_md_frame_format(void) {
	return &g_fmt;
}

// YM2612 + SN76489 at 53,267 Hz, mixed and resampled to the output rate,
// exactly the frame's share.
uint32_t rm_md_audio(int16_t* out, uint32_t cap) {
	g_due += g_rate / RM_MD_FPS;
	uint32_t want = (uint32_t)g_due;
	g_due -= want;
	if (want > cap) want = cap;
	int n = ym2612_index > sn76489_index ? ym2612_index : sn76489_index;
	if (n > MD_AUDIO_MAX) n = MD_AUDIO_MAX;
	if (n < 2) {
		memset(out, 0, want * sizeof(int16_t));
		return want;
	}
	// Each output sample is the average of the input it spans (about 1.7
	// samples at 53,267 -> 32,000 Hz), weighted by overlap: a box filter.
	// Picking the nearest input sample instead folded everything above
	// 16 kHz back down as aliasing, and the uneven pick pattern added grit:
	// the Genesis sounded "crispy" on the board's amp.
	uint32_t r = (uint32_t)(((uint64_t)n << 16) / want);  // input per output, 16.16
	uint32_t a = 0;
	for (uint32_t i = 0; i < want; i++) {
		uint32_t b = i + 1 == want ? (uint32_t)n << 16 : a + r;
		int64_t acc = 0;
		for (uint32_t p = a; p < b;) {
			int k = (int)(p >> 16);
			uint32_t next = ((uint32_t)(k + 1) << 16) < b ? (uint32_t)(k + 1) << 16 : b;
			int32_t ym = k < ym2612_index ? gwenesis_ym2612_buffer[k] : 0;
			int32_t sn = k < sn76489_index ? gwenesis_sn76489_buffer[k] : 0;
			acc += (int64_t)(ym + sn / 2) * (next - p);
			p = next;
		}
		int32_t m = b > a ? (int32_t)(acc / (int64_t)(b - a)) : 0;
		out[i] = (int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
		a = b;
	}
	return want;
}

bool rm_md_has_battery(void) {
	return false;
}  // GwENESIS doesn't emulate cartridge SRAM
bool rm_md_save(void) {
	return false;
}

bool rm_md_state_save(const char* path) {
	if (!g_running || !path) return false;
	char tmp[520];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	if (!(g_state = fopen(tmp, "wb"))) return false;
	g_state_errors = 0;
	gwenesis_save_state();
	bool ok = fclose(g_state) == 0 && g_state_errors == 0;
	g_state = NULL;
	if (!ok) return remove(tmp), false;
	remove(path);
	return rename(tmp, path) == 0;
}

bool rm_md_state_load(const char* path) {
	if (!g_running || !path || !(g_state = fopen(path, "rb"))) return false;
	g_state_errors = 0;
	gwenesis_load_state();
	fclose(g_state);
	g_state = NULL;
	return g_state_errors == 0;
}

void rm_md_reset(void) {
	if (g_running) reset_emulation();
}

const char* rm_md_info(void) {
	snprintf(g_info, sizeof(g_info), "%ux%u", g_fmt.w, g_fmt.h);
	return g_info;
}
