// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The Atari ST around the 68000 (see st.h): timing, shifter, MFP 68901, the
// keyboard processor (its commands, not its program), WD1772 and DMA, YM2149.
//
// Time is counted in CPU cycles since the start. The CPU runs up to the next
// thing that happens; a register write that changes what happens next ends its
// run early (st_cpu_cut).

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "machines/st/st_ste.h"

// The MFP's timers have a clock of their own, 2457600 Hz. In units of 1/9600
// CPU cycle one of its ticks is a whole number.
#define UNITS 9600
#define MFP_TICK 31333  // 8021248 / 2457600 * 9600

#define FIRST_LINE 63  // of the picture
#define PICTURE_LINES 200
#define FRAME_SIZE (640 * 400 * sizeof(uint16_t))
#define LEFT 56           // cycle in the line where the picture begins, and where it ends
#define RIGHT 376
#define TIMER_B_AFTER 24  // cycles after the end of the line's picture that timer B counts it
#define KEYBOARD_BYTE 10240  // cycles to send one, at 7812.5 baud
#define NEVER INT64_MAX

// The monochrome monitor's picture, 640x400
#define MONO_FIRST_LINE 34
#define MONO_PICTURE_LINES 400
#define MONO_PICTURE_CYCLES 160  // of a line, from its beginning
#define MONO_LINE_BYTES 80

enum {  // MFP interrupt channels
	MFP_ACIA = 6,
	MFP_BLITTER = 3,
	MFP_FDC = 7,
	MFP_TIMER_D = 4,
	MFP_TIMER_C = 5,
	MFP_TIMER_B = 8,
	MFP_TIMER_A = 13,
	MFP_MONITOR = 15,  // and the end of the STE's sound
};

typedef struct {
	uint8_t mode;  // as in the control register: 0 stopped, 1-7 a prescaler, 8 counts events
	uint8_t data;  // what it starts again from
	uint8_t count;  // when stopped or counting events
	int64_t next;   // in units, when it gets to 0
	int64_t at;     // the same in cycles, rounded up: the board divides 64 bits slowly
} mfp_timer_t;

typedef struct {
	int64_t now;  // when the CPU's current run began
	int64_t line_start;
	int line;
	bool vbl, hbl;  // waiting interrupts

	// MFP
	uint8_t gpip_out, aer, ddr, vr, tcdcr;
	uint16_t ier, ipr, isr, imr;
	mfp_timer_t timer[4];

	// Keyboard: ACIA and processor
	uint8_t acia_ctrl, acia_data;
	bool acia_full;
	uint8_t out[256];  // bytes on their way to the ST
	uint8_t out_head, out_tail;
	bool mouse_absolute;  // the program asks where it is, instead of being told
	uint8_t mouse_clicks;
	int16_t mouse_x, mouse_y, mouse_max_x, mouse_max_y;
	int64_t out_next;
	uint8_t cmd[8], cmd_len, cmd_need;
	uint16_t cmd_skip;
	bool mouse_on, mouse_y_up, joy_events, paused;
	uint8_t mouse_action;
	uint8_t joy, joy_sent, mouse_buttons;

	// Shifter
	uint32_t video_base, video_at;  // video_at: where the line begins
	int64_t video_line_start;  // the line that the picture is made up to; may be a little ahead of line_start
	int video_line, video_cycle;   // and how far in it
	int16_t video_from, video_to;  // the cycles where memory is read for it; -1: not decided yet
	int16_t video_drawn;           // the cycle up to which it is in the picture
	bool video_on, video_next;     // between the top and the bottom border: this line, the next one
	bool video_left;               // the next line begins early
	bool video_60;                 // began at 60 Hz's first line
	uint8_t sync, res, mmu;
	uint16_t palette[16];

	// DMA and floppy controller
	uint16_t dma_mode, dma_count;
	uint32_t dma_at;
	uint8_t dma_fifo[16], dma_fill;
	uint16_t dma_bytes;  // of the current 512
	uint8_t fdc_cmd, fdc_status, fdc_track, fdc_sector, fdc_data, head_track;  // the head of drive A
	bool fdc_irq, fdc_type1, dma_error;
	int64_t fdc_next, motor_off;
	int fdc_step;       // what the command does next
	int fdc_found;      // the sector it reads, in the track's list
	int fdc_at;         // how much of it has been read
	int8_t fdc_dir;
	int64_t disk_from;  // when the disk last put in is there: drive A
	uint32_t random;

	// YM2149
	uint8_t psg_reg, psg[16];
	uint32_t tone_pos[3], noise_pos, env_pos, noise;
	uint8_t tone_out;
	int env_step;
	int64_t psg_at;     // cycles, how far the sound is made
	uint32_t psg_frac;  // of a sample
	uint32_t step_frac;
	int32_t dc;
	bool joy_wanted;  // see st_wants_joystick(). Last, where older save states have a 0.
} st_t;

static st_t g;
static st_more_t g_more;  // the rest of the state, which older save states lack
static st_disk_t* g_disk[2];  // in drives A and B
static uint32_t g_rate;
static uint16_t* g_frame;
static uint16_t* g_mono_frame;  // st_frame_1bit()
static uint16_t g_w = 320;
static bool g_draw;
static bool g_joy_button;  // the joystick's fire button is the right mouse button now
static int g_first_line = FIRST_LINE;  // of the monitor's, at the top of the picture
static int16_t g_audio[2048];
static uint32_t g_audio_n;
static uint32_t g_planes[256];  // a byte of one bit plane, its 8 pixels as 4 bits each
static int32_t g_volume[32];

static int64_t now(void) {
	return g.now + st_cpu_elapsed();
}

// ---- Interrupts and the MFP ---------------------------------------------------------

static int highest(uint16_t bits) {
	return bits ? 31 - __builtin_clz(bits) : -1;
}

static void update_irq(void) {
	const int waiting = highest(g.ipr & g.imr);
	st_cpu_irq(waiting > highest(g.isr) ? 6 : g.vbl ? 4 : g.hbl ? 2 : 0);
}

int st_int_ack(int level) {
	int vector = -1;
	// The CPU waits this long for the answer, 4 cycles more on average for the
	// picture's. Programs for the STE open the top
	// border with a pulse that is only 24 cycles long (Obsession). What there is
	// for the ST runs without it, and its pictures were compared that way.
	if (g_ste.on) st_cpu_use(level == 6 ? 12 : 16);
	if (level == 6) {
		const int ch = highest(g.ipr & g.imr);
		if (ch < 0) return 24;  // spurious
		g.ipr &= (uint16_t) ~(1u << ch);
		if (g.vr & 8) g.isr |= (uint16_t)(1u << ch);
		vector = (g.vr & 0xf0) | ch;
	} else if (level == 4) {
		g.vbl = false;
	} else {
		g.hbl = false;
	}
	update_irq();
	return vector;
}

static void mfp_raise(int channel) {
	if (g.ier & (1u << channel)) g.ipr |= (uint16_t)(1u << channel);
}

static bool acia_irq(void) {
	return g.acia_full && (g.acia_ctrl & 0x80);
}

static uint8_t gpip(void) {
	uint8_t in = g_more.mono ? 0x7f : 0xff;  // bit 7: a color monitor
	if (g_ste.playing) in ^= 0x80;  // the same wire tells of both
	if (g_ste.blit_irq) in &= (uint8_t)~0x08;
	if (g.fdc_irq) in &= (uint8_t)~0x20;
	if (acia_irq()) in &= (uint8_t)~0x10;
	in &= (uint8_t)~0x01;  // printer: not busy
	return (uint8_t)((in & ~g.ddr) | (g.gpip_out & g.ddr));
}

// After a change of one of the inputs in use: the edge the program chose
// raises the interrupt.
static void gpip_edge(uint8_t before) {
	const uint8_t after = gpip(), changed = before ^ after;
	if ((changed & 0x20) && !!(after & 0x20) == !!(g.aer & 0x20)) mfp_raise(MFP_FDC);
	if ((changed & 0x10) && !!(after & 0x10) == !!(g.aer & 0x10)) mfp_raise(MFP_ACIA);
	if ((changed & 0x80) && !!(after & 0x80) == !!(g.aer & 0x80)) mfp_raise(MFP_MONITOR);
	if ((changed & 0x08) && !!(after & 0x08) == !!(g.aer & 0x08)) mfp_raise(MFP_BLITTER);
}

static const uint8_t PRESCALE[8] = {0, 4, 10, 16, 50, 64, 100, 200};
static const uint8_t TIMER_CHANNEL[4] = {MFP_TIMER_A, MFP_TIMER_B, MFP_TIMER_C, MFP_TIMER_D};

static int64_t timer_tick(const mfp_timer_t* t) {
	return (int64_t)PRESCALE[t->mode & 7] * MFP_TICK;
}

static bool timer_runs(const mfp_timer_t* t) {
	return (t->mode & 7) != 0;
}

static void timer_next(mfp_timer_t* t, int64_t next) {
	t->next = next;
	t->at = (next + UNITS - 1) / UNITS;
	// The CPU sees the MFP's interrupt 4 cycles later. Substation's menu opens the
	// top border from timer A and misses its line without that. Only for the STE,
	// as in st_int_ack().
	if (g_ste.on) t->at += 4;
}

// A timer whose interrupt is off (as TOS leaves timer D, the serial port's
// clock, which ends every 26 cycles) doesn't stop the CPU. This catches up on
// what it has missed, before anything looks at it or changes it.
static void timer_catch_up(int i) {
	mfp_timer_t* t = &g.timer[i];
	const int64_t n = now();
	if (!timer_runs(t) || t->at > n || (g.ier & (1u << TIMER_CHANNEL[i]))) return;
	const int64_t period = (t->data ? t->data : 256) * timer_tick(t);
	timer_next(t, t->next + ((n * UNITS - t->next) / period + 1) * period);
}

static uint8_t timer_count(int i) {
	timer_catch_up(i);
	const mfp_timer_t* t = &g.timer[i];
	if (!timer_runs(t)) return t->count;
	const int64_t left = t->next - now() * UNITS, tick = timer_tick(t);
	return left <= 0 ? 1 : (uint8_t)((left + tick - 1) / tick);
}

static void timer_mode(int i, uint8_t mode) {
	mfp_timer_t* t = &g.timer[i];
	mode &= 15;
	if (mode == t->mode) return;
	t->count = timer_count(i);
	t->mode = mode;
	if (timer_runs(t)) timer_next(t, now() * UNITS + (t->count ? t->count : 256) * timer_tick(t));
	st_cpu_cut();
}

static void timer_data(int i, uint8_t v) {
	mfp_timer_t* t = &g.timer[i];
	timer_catch_up(i);  // with the old value
	t->data = v;
	if (!t->mode) t->count = v;
}

static void timers_due(void) {
	for (int i = 0; i < 4; i++) {
		mfp_timer_t* t = &g.timer[i];
		if (!timer_runs(t) || t->at > g.now || !(g.ier & (1u << TIMER_CHANNEL[i]))) continue;
		mfp_raise(TIMER_CHANNEL[i]);
		const int64_t period = (t->data ? t->data : 256) * timer_tick(t);
		do timer_next(t, t->next + period);
		while (t->at <= g.now);
	}
}

static void timer_event(int i) {
	mfp_timer_t* t = &g.timer[i];
	if (t->mode != 8) return;
	if (--t->count == 0) {
		t->count = t->data;
		mfp_raise(TIMER_CHANNEL[i]);
	}
}

static void timer_b_event(void) {
	timer_event(1);
}

int64_t st_now(void) {
	return now();
}

uint8_t st_gpip(void) {
	return gpip();
}

void st_gpip_changed(uint8_t before) {
	gpip_edge(before);
	st_cpu_cut();
}

// Timer A can count how often the STE's sound begins or ends
void st_timer_a_input(bool high) {
	if (high == !!(g.aer & 0x10)) timer_event(0);
}

static bool g_cpu_runs;

void st_bus_taken(int cycles) {
	if (g_cpu_runs) {
		st_cpu_use(cycles);
		st_cpu_cut();
	} else {
		g.now += cycles;
	}
}

static uint8_t mfp_read(int reg) {
	switch (reg) {
		case 0: return gpip();
		case 1: return g.aer;
		case 2: return g.ddr;
		case 3: return g.ier >> 8;
		case 4: return (uint8_t)g.ier;
		case 5: return g.ipr >> 8;
		case 6: return (uint8_t)g.ipr;
		case 7: return g.isr >> 8;
		case 8: return (uint8_t)g.isr;
		case 9: return g.imr >> 8;
		case 10: return (uint8_t)g.imr;
		case 11: return g.vr;
		case 12: return g.timer[0].mode;
		case 13: return g.timer[1].mode;
		case 14: return g.tcdcr;
		case 15:
		case 16:
		case 17:
		case 18: return timer_count(reg - 15);
		case 22: return 0x80;  // serial port: ready to send
		default: return 0;
	}
}

static uint16_t with_byte(uint16_t old, bool high, uint8_t v) {
	return high ? (uint16_t)((old & 0x00ff) | v << 8) : (uint16_t)((old & 0xff00) | v);
}

static void mfp_write(int reg, uint8_t v) {
	const uint8_t before = gpip();
	switch (reg) {
		case 0: g.gpip_out = v; break;
		case 1: g.aer = v; break;
		case 2: g.ddr = v; break;
		case 3:
		case 4:
			for (int i = 0; i < 4; i++) timer_catch_up(i);  // what ended while it was off raises nothing
			g.ier = with_byte(g.ier, reg == 3, v);
			g.ipr &= g.ier;
			break;
		case 5: g.ipr &= (uint16_t)(v << 8 | 0xff); break;
		case 6: g.ipr &= (uint16_t)(0xff00 | v); break;
		case 7: g.isr &= (uint16_t)(v << 8 | 0xff); break;
		case 8: g.isr &= (uint16_t)(0xff00 | v); break;
		case 9:
		case 10: g.imr = with_byte(g.imr, reg == 9, v); break;
		case 11:
			g.vr = v;
			if (!(v & 8)) g.isr = 0;
			break;
		case 12: timer_mode(0, v); break;
		case 13: timer_mode(1, v); break;
		case 14:
			g.tcdcr = v;
			timer_mode(2, v >> 4 & 7);
			timer_mode(3, v & 7);
			break;
		case 15:
		case 16:
		case 17:
		case 18: timer_data(reg - 15, v); break;
		default: break;
	}
	if (reg <= 2) gpip_edge(before);
	update_irq();
	st_cpu_cut();
}

// ---- Keyboard, mouse, joystick --------------------------------------------------------

static void to_st(uint8_t b) {
	if ((uint8_t)(g.out_tail + 1) == g.out_head) return;  // full: lost
	if (g.out_head == g.out_tail && g.out_next < now() + KEYBOARD_BYTE) g.out_next = now() + KEYBOARD_BYTE;
	g.out[g.out_tail++] = b;
	st_cpu_cut();
}

static bool out_room(int n) {
	return 255 - (uint8_t)(g.out_tail - g.out_head) >= n;
}

static void keyboard_due(void) {
	if (g.out_head == g.out_tail || g.now < g.out_next) return;
	g.out_next = g.now + KEYBOARD_BYTE;
	if (g.acia_full) return;  // not read yet; a real one would lose the old byte
	const uint8_t before = gpip();
	g.acia_data = g.out[g.out_head++];
	g.acia_full = true;
	gpip_edge(before);
}

static void keyboard_reset(void) {
	g.mouse_on = g.joy_events = true;
	g.mouse_y_up = g.paused = false;
	g.mouse_action = 0;
	g.mouse_absolute = false;
	g.joy_sent = g.joy;
}

// How many bytes follow a command
static int cmd_length(uint8_t c) {
	switch (c) {
		case 0x07:
		case 0x17:
		case 0x80: return 1;
		case 0x0a:
		case 0x0b:
		case 0x0c:
		case 0x21:
		case 0x22: return 2;
		case 0x20: return 3;
		case 0x09: return 4;
		case 0x0e: return 5;
		case 0x19:
		case 0x1b: return 6;
		default: return 0;
	}
}

static void keyboard_command(void) {
	const uint8_t* c = g.cmd;
	if (c[0] != 0x13) g.paused = false;
	switch (c[0]) {
		case 0x80:
			if (c[1] != 1) break;
			keyboard_reset();
			g.out_head = g.out_tail = 0;
			g.out_next = now() + ST_CLOCK / 20;
			to_st(0xf1);
			break;
		case 0x07: g.mouse_action = c[1]; break;
		case 0x08:
		case 0x0a:
			g.mouse_on = true;
			g.mouse_absolute = g.joy_wanted = false;
			break;
		case 0x09:
			g.mouse_on = g.mouse_absolute = true;
			g.joy_wanted = false;
			g.mouse_max_x = (int16_t)(c[1] << 8 | c[2]);
			g.mouse_max_y = (int16_t)(c[3] << 8 | c[4]);
			break;
		case 0x0d:
			to_st(0xf7);
			to_st(g.mouse_clicks);  // since it was last asked
			to_st((uint8_t)(g.mouse_x >> 8));
			to_st((uint8_t)g.mouse_x);
			to_st((uint8_t)(g.mouse_y >> 8));
			to_st((uint8_t)g.mouse_y);
			g.mouse_clicks = 0;
			break;
		case 0x0e:
			g.mouse_x = (int16_t)(c[2] << 8 | c[3]);
			g.mouse_y = (int16_t)(c[4] << 8 | c[5]);
			break;
		case 0x0f: g.mouse_y_up = true; break;
		case 0x10: g.mouse_y_up = false; break;
		case 0x12:
			g.mouse_on = false;
			g.joy_wanted = true;
			break;
		case 0x13: g.paused = true; break;
		case 0x14:
			g.joy_events = g.joy_wanted = true;
			g.mouse_on = false;
			break;
		case 0x15:
			g.joy_events = false;
			g.mouse_on = false;
			g.joy_wanted = true;
			break;
		case 0x16:
			if (!g.mouse_absolute) g.joy_wanted = true;
			to_st(0xfd);
			to_st(0);
			to_st(g.joy);
			break;
		case 0x1a: g.joy_events = false; break;
		case 0x1c:  // the clock
			to_st(0xfc);
			for (int i = 0; i < 6; i++) to_st(i == 1 || i == 2 ? 1 : 0);
			break;
		case 0x20: g.cmd_skip = c[3]; break;
		default: break;
	}
}

static void from_st(uint8_t b) {
	if (g.cmd_skip) {
		g.cmd_skip--;
		return;
	}
	if (!g.cmd_len) g.cmd_need = (uint8_t)(1 + cmd_length(b));
	g.cmd[g.cmd_len++] = b;
	if (g.cmd_len < g.cmd_need) return;
	g.cmd_len = 0;
	keyboard_command();
}

bool st_key(uint8_t scancode, bool down) {
	if (!out_room(1)) return false;
	to_st((uint8_t)(scancode | (down ? 0 : 0x80)));
	return true;
}

// A reset of the keyboard doesn't change it, though it switches the mouse on:
// Turrican does that and then listens to the joystick.
bool st_wants_joystick(void) {
	return g.joy_wanted;
}

void st_joystick(uint8_t bits) {
	// The fire button and the right mouse button are the same line. With the
	// mouse on it is the mouse's: Speedball 2's title waits for that.
	g_joy_button = g.mouse_on && (bits & ST_JOY_FIRE);
	if (g_joy_button) bits &= (uint8_t)~ST_JOY_FIRE;
	g.joy = bits;
	if (!g.joy_events || g.paused || bits == g.joy_sent || !out_room(8)) return;
	g.joy_sent = bits;
	to_st(0xff);
	to_st(bits);
}

bool st_mouse(int dx, int dy, bool left, bool right) {
	right |= g_joy_button;
	const uint8_t buttons = (uint8_t)((left ? 2 : 0) | (right ? 1 : 0));
	const uint8_t changed = buttons ^ g.mouse_buttons;
	if (!g.mouse_on || g.paused || (!dx && !dy && !changed)) return true;
	if (!out_room(8)) return false;
	g.mouse_buttons = buttons;
	if (g.mouse_absolute) {
		const int x = g.mouse_x + dx, y = g.mouse_y + (g.mouse_y_up ? -dy : dy);
		g.mouse_x = (int16_t)(x < 0 ? 0 : x > g.mouse_max_x ? g.mouse_max_x : x);
		g.mouse_y = (int16_t)(y < 0 ? 0 : y > g.mouse_max_y ? g.mouse_max_y : y);
		if (changed & 1) g.mouse_clicks |= right ? 1 : 2;
		if (changed & 2) g.mouse_clicks |= left ? 4 : 8;
	}
	if (g.mouse_action & 4) {  // the buttons are keys too; No Second Prize reads the packet
		if (changed & 2) st_key(0x74, left);
		if (changed & 1) st_key(0x75, right);
	}
	if (g.mouse_absolute) return true;
	to_st((uint8_t)(0xf8 | buttons));
	to_st((uint8_t)(int8_t)dx);
	to_st((uint8_t)(int8_t)(g.mouse_y_up ? -dy : dy));
	return true;
}

// ---- Floppy ---------------------------------------------------------------------------

#define TURN 1604250     // cycles for a turn of the disk: 5 a second
#define MS (ST_CLOCK / 1000)
#define FAST_SECTOR 20000  // plain images don't turn: reading them takes a tenth of the time

static bool selected(void) {
	return (g.psg[14] & 6) != 6;
}

// The drive that is selected: 0 is A, also if none is, 1 is B
static int drive(void) {
	return (g.psg[14] & 6) == 2;
}

static uint8_t* head(void) {
	return drive() ? &g_more.head_b : &g.head_track;
}

static int64_t disk_from(void) {
	return drive() ? g_more.disk_from_b : g.disk_from;
}

static bool disk_ready(void) {
	return selected() && g_disk[drive()] && g.now >= disk_from();
}

static const st_track_t* head_track(void) {
	return &g_disk[drive()]->track[*head() * 2 + (g.psg[14] & 1 ? 0 : 1)];
}

static bool turns(void) {
	return g_disk[drive()] && !g_disk[drive()]->spt;
}

// Whether a sector comes only when the disk has turned to it. Games that read
// sector by sector miss the next one each time and load for minutes, so
// tracks without anything special are read at once.
static bool sectors_turn(const st_track_t* t) {
	return turns() && !t->usual;
}

// Cycles for a sector that doesn't wait for the disk to turn. Disks with fuzzy
// sectors take as long as an Atari needs for one after the other, a tenth of a
// turn each: Speedball 2 decrypts itself while it loads, four bytes in each
// picture, and crashes when the disk is done first.
static int sector_time(void) {
	return turns() && g_disk[drive()]->fuzzy ? TURN / 10 : FAST_SECTOR;
}

static void fdc_irq(bool on) {
	const uint8_t before = gpip();
	g.fdc_irq = on;
	gpip_edge(before);
}

// The DMA chip writes to memory only when it has 16 bytes. What is left of a
// shorter transfer stays in it.
static void dma_to_ram(const uint8_t* p, int n) {
	for (int i = 0; i < n; i++) {
		if (!g.dma_count) return;
		g.dma_fifo[g.dma_fill++] = p[i];
		if (g.dma_fill < 16) continue;
		g.dma_fill = 0;
		for (int k = 0; k < 16; k += 2, g.dma_at += 2)
			if (g.dma_at < st_ram_size && g.dma_at >= 8)
				st_ram[g.dma_at >> 1] = (uint16_t)(g.dma_fifo[k] << 8 | g.dma_fifo[k + 1]);
		g.dma_bytes += 16;
		if (g.dma_bytes >= 512) {
			g.dma_bytes = 0;
			g.dma_count--;
		}
	}
}

static void dma_from_ram(uint8_t* p, int n) {
	for (int i = 0; i + 1 < n; i += 2, g.dma_at += 2) {
		const uint16_t v = g.dma_at < st_ram_size ? st_ram[g.dma_at >> 1] : 0xffff;
		p[i] = v >> 8;
		p[i + 1] = (uint8_t)v;
	}
	if (g.dma_count) g.dma_count--;
}

static void fdc_finish(uint8_t status) {
	g.fdc_status = status;
	g.fdc_next = NEVER;
	g.motor_off = g.now + 2 * (int64_t)ST_CLOCK;
	fdc_irq(true);
}

// Cycles until a place on the track comes under the head. The place right
// under it has just gone by.
static int until(const st_track_t* t, int at) {
	const int place = (int)((int64_t)at * TURN / t->length), here = (int)(g.now % TURN);
	return place > here ? place - here : place + TURN - here;
}

// The next sector header; number < 0: any, else with this number and the
// track register's track. -1: there is none.
static int next_sector(int number, int* wait) {
	if (!disk_ready()) return -1;
	const st_track_t* t = head_track();
	int best = -1;
	for (int i = 0; i < t->count; i++) {
		const st_sector_t* s = &t->sector[i];
		if (number >= 0 && (s->id[2] != number || s->id[0] != g.fdc_track || !s->data)) continue;
		const int w = turns() ? until(t, s->at) : i * 100;
		if (best >= 0 && w >= *wait) continue;
		best = i;
		*wait = w;
	}
	return best;
}

static void fdc_give_up(void) {  // five turns without finding it
	g.fdc_step = 9;
	g.fdc_next = g.now + (turns() ? 5 * (int64_t)TURN : FAST_SECTOR);
}

static uint8_t random_byte(void) {
	g.random = g.random * 1103515245 + 12345;
	return (uint8_t)(g.random >> 16);
}

static void read_sector_data(const st_sector_t* s, int from, int n) {
	uint8_t b[1024];
	memcpy(b, s->data + from, n);
	if (s->fuzzy)
		for (int i = 0; i < n; i++) b[i] = (uint8_t)((b[i] & s->fuzzy[from + i]) | (random_byte() & ~s->fuzzy[from + i]));
	dma_to_ram(b, n);
}

// A track as it is read, made from its sectors if the image doesn't have it
static void read_whole_track(const st_track_t* t) {
	int at = 0;
	const uint8_t gap = 0x4e, zero = 0, sync = 0xa1, id = 0xfe, data = 0xfb;
	for (int i = 0; i < t->count; i++) {
		const st_sector_t* s = &t->sector[i];
		for (; at < s->at - 16; at++) dma_to_ram(&gap, 1);
		for (int k = 0; k < 12; k++) dma_to_ram(&zero, 1);
		for (int k = 0; k < 3; k++) dma_to_ram(&sync, 1);
		dma_to_ram(&id, 1);
		dma_to_ram(s->id, 6);
		for (int k = 0; k < 22; k++) dma_to_ram(&gap, 1);
		for (int k = 0; k < 12; k++) dma_to_ram(&zero, 1);
		for (int k = 0; k < 3; k++) dma_to_ram(&sync, 1);
		dma_to_ram(&data, 1);
		if (s->data) dma_to_ram(s->data, st_sector_size(s));
		dma_to_ram(&gap, 1);
		dma_to_ram(&gap, 1);
		at += 62 + st_sector_size(s);
	}
	for (; at < t->length; at++) dma_to_ram(&gap, 1);
}

static int piece_time(const st_sector_t* s) {  // cycles for 16 bytes
	const int64_t us = s->time ? s->time : st_sector_size(s) * 32;
	return (int)(us * MS / 1000 * 16 / st_sector_size(s));
}

static void fdc_due(void) {
	if (g.now < g.fdc_next) return;
	const uint8_t c = g.fdc_cmd;
	if (g.fdc_step == 9) return fdc_finish(0x10);
	if (!(c & 0x80)) {  // the head has moved
		if (!(c & 4)) return fdc_finish(0);
		int wait = 0;  // is it where it should be?
		const int i = next_sector(-1, &wait);
		if (i < 0 || head_track()->sector[i].id[0] != g.fdc_track) return fdc_give_up();
		return fdc_finish(0);
	}
	if (!disk_ready()) return fdc_give_up();
	const st_track_t* t = head_track();
	switch (c & 0xf0) {
		case 0x80:
		case 0x90:
		case 0xa0:
		case 0xb0: {
			int wait = 0;
			if (g.fdc_step == 0) {
				g.fdc_found = next_sector(g.fdc_sector, &wait);
				if (g.fdc_found < 0) return fdc_give_up();
				const st_sector_t* s = &t->sector[g.fdc_found];
				g.fdc_step = 1;
				g.fdc_at = 0;
				// The header and the gap after it, at 32 us a byte
				g.fdc_next = g.now + (sectors_turn(t) ? wait + 50 * 32 * MS / 1000 + piece_time(s) : sector_time());
				return;
			}
			if (g.fdc_found < 0 || g.fdc_found >= t->count) return fdc_give_up();
			const st_sector_t* s = &t->sector[g.fdc_found];
			// Another one if the program has changed the side meanwhile
			if (!s->data || g.fdc_at >= st_sector_size(s)) return fdc_give_up();
			if (c & 0x20) {
				st_disk_write(g_disk[drive()]);
				dma_from_ram(s->data, st_sector_size(s));
				st_disk_wrote(g_disk[drive()], s->data, st_sector_size(s));
			} else if (sectors_turn(t)) {
				// Piece by piece: copy protections measure how fast the data comes
				read_sector_data(s, g.fdc_at, 16);
				g.fdc_at += 16;
				if (g.fdc_at < st_sector_size(s)) {
					g.fdc_next += piece_time(s);
					return;
				}
			} else {
				read_sector_data(s, 0, st_sector_size(s));
			}
			if ((s->status & 8) || !(c & 0x10)) return fdc_finish(s->status);
			g.fdc_sector++;
			g.fdc_step = 0;
			g.fdc_next = g.now;  // goes on until there is no such sector
			return fdc_due();
		}
		case 0xc0: {
			int wait = 0;
			if (g.fdc_step == 0) {
				g.fdc_found = next_sector(-1, &wait);
				if (g.fdc_found < 0) return fdc_give_up();
				g.fdc_step = 1;
				g.fdc_next = g.now + (turns() ? wait + 10 * 32 * MS / 1000 : 2000);
				return;
			}
			if (g.fdc_found < 0 || g.fdc_found >= t->count) return fdc_give_up();
			dma_to_ram(t->sector[g.fdc_found].id, 6);
			g.fdc_sector = t->sector[g.fdc_found].id[0];
			return fdc_finish(0);
		}
		case 0xe0:
			if (g.fdc_step == 0) {
				g.fdc_step = 1;
				g.fdc_at = 0;
				g.fdc_next = g.now + (!turns() ? FAST_SECTOR : until(t, 0) + (t->image ? 0 : TURN));
				return;
			}
			if (t->image && g.fdc_at < t->image_size) {
				const int n = t->image_size - g.fdc_at < 16 ? t->image_size - g.fdc_at : 16;
				dma_to_ram(t->image + g.fdc_at, n);
				g.fdc_at += n;
				g.fdc_next += (int64_t)TURN * n / t->image_size;
				return;
			}
			if (t->image) return fdc_finish(0);
			read_whole_track(t);
			return fdc_finish(0);
		default: return fdc_finish(0x40);  // formatting: write protected
	}
}

static void fdc_command(uint8_t c) {
	fdc_irq(false);
	if ((c & 0xf0) == 0xd0) {  // stop
		if (g.fdc_next == NEVER) {
			// Nothing to stop: the last command's errors are forgotten too. No Second
			// Prize reads its scores past the track's end and counts on it.
			g.fdc_type1 = true;
			g.fdc_status = 0;
		}
		g.fdc_next = NEVER;
		g.fdc_status &= 0xfe;
		g.motor_off = now() + 2 * (int64_t)ST_CLOCK;
		if (c & 0x0f) fdc_irq(true);
		return;
	}
	const bool spins = now() < g.motor_off;
	g.motor_off = NEVER;
	g.fdc_cmd = c;
	g.fdc_status = 1;
	g.fdc_type1 = !(c & 0x80);
	g.fdc_step = 0;
	int64_t time = 0;
	if (g.fdc_type1) {
		const int from = *head();
		int to = from;
		switch (c & 0xe0) {
			case 0x00:
				to = c & 0x10 ? from + g.fdc_data - g.fdc_track : 0;
				g.fdc_track = c & 0x10 ? g.fdc_data : 0;
				break;
			case 0x20: to = from + g.fdc_dir; break;
			case 0x40: to = from + (g.fdc_dir = 1); break;
			default: to = from + (g.fdc_dir = -1); break;
		}
		if ((c & 0xe0) && (c & 0x10)) g.fdc_track = (uint8_t)(g.fdc_track + g.fdc_dir);
		*head() = (uint8_t)(to < 0 ? 0 : to >= ST_DISK_TRACKS ? ST_DISK_TRACKS - 1 : to);
		static const uint8_t RATE[4] = {6, 12, 2, 3};
		const int steps = abs(*head() - from);
		time = turns() ? (int64_t)(steps * RATE[c & 3] + (c & 4 ? 15 : 0)) * MS + 1000 : 4000 + 2000 * steps;
	} else if (turns()) {
		time = c & 4 ? 15 * MS : 200;
	} else {
		time = 200;
	}
	if (!spins && !(c & 8) && turns()) time += 6 * (int64_t)TURN;  // the motor gets up to speed
	g.fdc_next = now() + time;
	st_cpu_cut();
}

static uint8_t fdc_status(void) {
	uint8_t s = g.fdc_status;
	const int64_t t = now();
	if (t < g.motor_off) s |= 0x80;
	if (g.fdc_type1) {
		s |= 0x20;
		if (selected() && !*head()) s |= 0x04;
		if (t < g.motor_off && t % TURN < 4 * MS) s |= 0x02;  // the index hole
		// While a disk is changed the slot is covered, which looks like write
		// protection. This is how TOS notices.
		if (selected() && t < disk_from()) s |= 0x40;
	}
	return s;
}

bool st_drive_runs(void) {
	return g.now < g.motor_off;
}

void st_change_disk(int to, st_disk_t* d) {
	g_disk[to] = d;
}

void st_insert(int to, st_disk_t* d) {
	g_disk[to] = d;
	// At power on it is there already: TOS looks for a disk to start from in the
	// first half second, and only once.
	*(to ? &g_more.disk_from_b : &g.disk_from) = g.now ? g.now + ST_CLOCK / 2 : 0;
	if (to == drive() && g.fdc_next != NEVER && !g.fdc_type1) fdc_give_up();
}

static uint16_t dma_read_data(void) {
	if (g.dma_mode & 0x10) return g.dma_count;
	if (g.dma_mode & 0x08) return 0xff;  // no hard disk
	switch (g.dma_mode >> 1 & 3) {
		case 0:
			fdc_irq(false);
			update_irq();
			return fdc_status();
		case 1: return g.fdc_track;
		case 2: return g.fdc_sector;
		default: return g.fdc_data;
	}
}

static void dma_write_data(uint16_t v) {
	if (g.dma_mode & 0x10) {
		g.dma_count = v & 0xff;
		return;
	}
	if (g.dma_mode & 0x08) return;
	switch (g.dma_mode >> 1 & 3) {
		case 0: fdc_command((uint8_t)v); break;
		case 1: g.fdc_track = (uint8_t)v; break;
		case 2: g.fdc_sector = (uint8_t)v; break;
		default: g.fdc_data = (uint8_t)v; break;
	}
	update_irq();
}

// ---- Sound ------------------------------------------------------------------------------

// The envelope's level now: 32 steps, then by the shape bits, in a loop of 64.
static int envelope(void) {
	const uint8_t shape = g.psg[13] & 15;
	const int half = g.env_step >> 5, at = g.env_step & 31;
	const bool up = shape & 4;
	if (half == 0) return up ? at : 31 - at;
	if (!(shape & 8)) return 0;                                              // once, then silent
	if (shape & 1) return (up != !!(shape & 2)) ? 31 : 0;                    // hold
	if (!(shape & 2)) return up ? at : 31 - at;                              // again
	return (half & 1 ? !up : up) ? at : 31 - at;                             // back and forth
}

static int32_t psg_level(void) {
	const uint8_t mix = g.psg[7];
	int32_t sum = 0;
	for (int c = 0; c < 3; c++) {
		const bool on = ((mix >> c | g.tone_out >> c) & 1) && ((mix >> (c + 3) | g.noise) & 1);
		if (!on) continue;
		const uint8_t v = g.psg[8 + c];
		sum += v & 16 ? g_volume[envelope()] : v & 15 ? g_volume[(v & 15) * 2 + 1] : 0;
	}
	return sum;
}

// The chip counts in steps of 8 of its 2 MHz cycles, 32 CPU cycles. Three tones,
// the noise and the envelope each do something at the end of their period.
enum { PSG_NOISE = 3, PSG_ENVELOPE = 4, PSG_PARTS = 5 };

static uint32_t* psg_pos(int part) {
	return part < 3 ? &g.tone_pos[part] : part == PSG_NOISE ? &g.noise_pos : &g.env_pos;
}

static void psg_event(int part, uint32_t times) {
	if (part < 3) {
		g.tone_out ^= (uint8_t)((times & 1) << part);
	} else if (part == PSG_NOISE) {
		uint32_t noise = g.noise;
		while (times--) noise = noise >> 1 | ((noise ^ noise >> 3) & 1) << 16;
		g.noise = noise;
	} else {
		const uint32_t to = (uint32_t)g.env_step + times;
		g.env_step = (int)(to < 96 ? to : 32 + (to & 31) + ((to >> 5) - 1) % 2 * 32);
	}
}

// Makes the sound up to a time, with the registers as they are. Only the parts
// that can be heard are followed step by step, from one event to the next; the
// others are brought up to date at the end.
static void psg_until(int64_t t) {
	static const uint32_t STEP = 32;
	const uint32_t per_sample = (uint32_t)(((uint64_t)ST_CLOCK << 8) / g_rate);  // cycles * 256
	const uint8_t* r = g.psg;
	uint32_t cycles = (g.psg_frac + per_sample) >> 8;
	if (g.psg_at + cycles > t) return;

	uint32_t period[PSG_PARTS];
	for (int c = 0; c < 3; c++) period[c] = (uint32_t)(r[2 * c] | (r[2 * c + 1] & 15) << 8);
	period[PSG_NOISE] = (r[6] & 31) * 2u;
	period[PSG_ENVELOPE] = (uint32_t)(r[11] | r[12] << 8);
	if (!period[PSG_NOISE]) period[PSG_NOISE] = 2;
	for (int i = 0; i < PSG_PARTS; i++)
		if (!period[i]) period[i] = 1;
	unsigned heard = 0;
	for (int c = 0; c < 3; c++) {
		if (!(r[8 + c] & 31)) continue;
		if (!(r[7] >> c & 1)) heard |= 1u << c;
		if (!(r[7] >> (c + 3) & 1)) heard |= 1u << PSG_NOISE;
		if (r[8 + c] & 16) heard |= 1u << PSG_ENVELOPE;
	}

	uint32_t all = 0;     // steps made here
	uint32_t behind = 0;  // of them, since the heard parts were last counted on
	uint32_t next = 0;    // steps to the next event of a heard part, from there
	int32_t level = psg_level();
	int32_t dc = g.dc;
	uint32_t frac = g.step_frac, n_audio = g_audio_n;
#define PSG_NEXT()                                                                  \
	do {                                                                            \
		next = UINT32_MAX;                                                          \
		for (int i = 0; i < PSG_PARTS; i++) {                                       \
			if (!(heard >> i & 1)) continue;                                        \
			const uint32_t pos = *psg_pos(i), to = pos < period[i] ? period[i] - pos : 1; \
			if (to < next) next = to;                                               \
		}                                                                           \
	} while (0)
	PSG_NEXT();
	do {
		g.psg_at += cycles;
		g.psg_frac = (g.psg_frac + per_sample) & 255;
		frac += cycles;
		uint32_t steps = frac / STEP;
		frac %= STEP;
		all += steps;
		int32_t v = level;
		if (behind + steps < next) {
			behind += steps;
		} else {
			const int32_t n = (int32_t)steps;
			int32_t sum = 0;
			while (behind + steps >= next) {
				const uint32_t to = next - behind;  // the event is in the last of these steps
				sum += level * (int32_t)(to - 1);
				for (int i = 0; i < PSG_PARTS; i++) {
					if (!(heard >> i & 1)) continue;
					uint32_t* pos = psg_pos(i);
					*pos += next;
					if (*pos >= period[i]) {
						*pos = 0;
						psg_event(i, 1);
					}
				}
				level = psg_level();
				sum += level;
				steps -= to;
				behind = 0;
				PSG_NEXT();
			}
			sum += level * (int32_t)steps;
			behind = steps;
			v = sum / n;
		}
		dc += ((v << 8) - dc) >> 10;
		const int32_t out = v - (dc >> 8);
		if (n_audio < sizeof(g_audio) / sizeof(g_audio[0]))
			g_audio[n_audio++] = (int16_t)(out > 32767 ? 32767 : out < -32768 ? -32768 : out);
		cycles = (g.psg_frac + per_sample) >> 8;
	} while (g.psg_at + cycles <= t);
#undef PSG_NEXT
	for (int i = 0; i < PSG_PARTS; i++) {
		uint32_t* pos = psg_pos(i);
		if (heard >> i & 1) {
			*pos += behind;
			continue;
		}
		const uint32_t to = *pos < period[i] ? period[i] - *pos : 1;
		if (all < to) {
			*pos += all;
		} else {
			psg_event(i, 1 + (all - to) / period[i]);
			*pos = (all - to) % period[i];
		}
	}
	g.dc = dc;
	g.step_frac = frac;
	g_audio_n = n_audio;
}

static void psg_write(uint8_t v) {
	const uint8_t r = g.psg_reg;
	if (r > 15) return;
	if (r < 14) psg_until(now());
	g.psg[r] = v;
	if (r == 13) g.env_step = 0, g.env_pos = 0;
}

// ---- Registers in memory ------------------------------------------------------------------

static bool io_answers(uint32_t a) {
	return a < 0xff8010 || (a >= 0xff8200 && a < 0xff8210) || (a >= 0xff8240 && a < 0xff8280) ||
	       (a >= 0xff8600 && a < 0xff8610) || (a >= 0xff8800 && a < 0xff8900) || (a >= 0xfffa00 && a < 0xfffa40) ||
	       (a >= 0xfffc00 && a < 0xfffe00);
}

static void video_until(int64_t t);
static void color_changes(int64_t t);
static void video_steps(int64_t t, bool draw);

// When the current instruction is at its register. Close enough for the ones
// that programs use for this.
static int64_t access_time(void) {
	return g.now + st_cpu_access();
}

// From one line of the monochrome picture to the next. The STE can skip some.
static uint32_t mono_line_bytes(void) {
	return MONO_LINE_BYTES + g_ste.line_offset * 2u + (g_ste.scroll ? 2 : 0);
}

static uint32_t video_counter(void) {
	if (g_more.mono) {
		const int line = g.line - MONO_FIRST_LINE;
		if (line < 0) return g.video_at;
		if (line >= MONO_PICTURE_LINES) return g.video_at + MONO_PICTURE_LINES * mono_line_bytes();
		const int64_t in = access_time() - g.line_start;
		return g.video_at + (uint32_t)line * mono_line_bytes() +
		       (in < MONO_PICTURE_CYCLES ? (uint32_t)in / 4 * 2 : mono_line_bytes());
	}
	video_steps(access_time(), false);
	const int seen = g.video_cycle - 8;  // it is a little late
	if (!g.video_on || g.video_from < 0 || seen <= g.video_from) return g.video_at;
	const bool over = g.video_to >= 0 && g.video_to < seen;
	return g.video_at + (uint32_t)((over ? g.video_to : seen) - g.video_from) / 4 * 2 + (over ? g_ste.line_extra : 0);
}

// The STE's registers among the shifter's
static void video_write_ste(uint32_t a, uint8_t v) {
	const int64_t t = access_time();
	switch (a) {
		case 0xff8205:
		case 0xff8207:
		case 0xff8209: {  // where the picture is read
			const int shift = (int)(0xff8209 - a) * 4;
			video_until(t);
			const uint32_t was = video_counter();
			g.video_at += ((was & ~(0xffu << shift)) | (uint32_t)v << shift) - was;
			g.video_at &= 0x3ffffe;
			break;
		}
		case 0xff820d: g_ste.base_low = v & 0xfe; break;
		case 0xff820f:
			video_until(t);
			g_ste.line_offset = v;
			break;
		case 0xff8264:
		case 0xff8265:
			video_until(t);
			g_ste.wider = !(a & 1) && !(v & 15) && g_ste.prefetch && g_ste.scroll && t - g_ste.scroll_at <= 40;
			g_ste.prefetch = a & 1;
			g_ste.scroll = v & 15;
			g_ste.scroll_at = t;
			break;
		default: break;
	}
}

static uint32_t picture_base(void) {
	return g.video_base | g_ste.base_low;
}

static uint8_t read8(uint32_t a) {
	if (a >= 0xff8240 && a < 0xff8260) {
		const uint16_t c = g.palette[(a - 0xff8240) >> 1];
		return a & 1 ? (uint8_t)c : c >> 8;
	}
	if (a >= 0xff8800 && a < 0xff8900) return !(a & 3) && g.psg_reg < 16 ? g.psg[g.psg_reg] : 0xff;
	if (a >= 0xfffa00 && a < 0xfffa40) return a & 1 ? mfp_read((int)(a - 0xfffa01) >> 1) : 0xff;
	switch (a) {
		case 0xff8001: return g.mmu;
		case 0xff8201: return g.video_base >> 16;
		case 0xff8203: return (uint8_t)(g.video_base >> 8);
		case 0xff8205: return video_counter() >> 16;
		case 0xff8207: return (uint8_t)(video_counter() >> 8);
		case 0xff8209: return (uint8_t)video_counter();
		case 0xff820a: return g.sync;
		case 0xff820d: return g_ste.on ? g_ste.base_low : 0xff;
		case 0xff820f: return g_ste.on ? g_ste.line_offset : 0xff;
		case 0xff8264: return g_ste.on ? 0 : 0xff;
		case 0xff8265: return g_ste.on ? g_ste.scroll : 0xff;
		case 0xff8260: return g.res;
		case 0xff8609: return g.dma_at >> 16;
		case 0xff860b: return (uint8_t)(g.dma_at >> 8);
		case 0xff860d: return (uint8_t)g.dma_at;
		case 0xfffc00: return (uint8_t)(2 | (g.acia_full ? 1 : 0) | (acia_irq() ? 0x80 : 0));
		case 0xfffc02: {
			const uint8_t before = gpip();
			g.acia_full = false;
			gpip_edge(before);
			update_irq();
			return g.acia_data;
		}
		case 0xfffc04: return 2;  // MIDI: ready to send, nothing comes
		case 0xfffc06: return 0;
		default: return 0xff;
	}
}

static void write8(uint32_t a, uint8_t v) {
	if (a >= 0xff8800 && a < 0xff8900) {
		if (!(a & 3)) g.psg_reg = v;
		if ((a & 3) == 2) psg_write(v);
		return;
	}
	if (a >= 0xfffa00 && a < 0xfffa40) {
		if (a & 1) mfp_write((int)(a - 0xfffa01) >> 1, v);
		return;
	}
	switch (a) {
		case 0xff8001: g.mmu = v; break;
		case 0xff8201: g.video_base = (g.video_base & 0x00ff00) | (uint32_t)(v & 0x3f) << 16; g_ste.base_low = 0; break;
		case 0xff8203: g.video_base = (g.video_base & 0xff0000) | (uint32_t)v << 8; g_ste.base_low = 0; break;
		case 0xff8205:
		case 0xff8207:
		case 0xff8209:
		case 0xff820d:
		case 0xff820f:
		case 0xff8264:
		case 0xff8265:
			if (g_ste.on) video_write_ste(a, v);
			break;
		case 0xff820a:
			video_until(access_time());
			g.sync = v;
			break;
		case 0xff8260:
			video_until(access_time());
			g.res = v & 3;
			break;
		case 0xff8609: g.dma_at = (g.dma_at & 0x00ffff) | (uint32_t)(v & 0x3f) << 16; break;
		case 0xff860b: g.dma_at = (g.dma_at & 0xff00ff) | (uint32_t)v << 8; break;
		case 0xff860d: g.dma_at = (g.dma_at & 0xffff00) | (v & 0xfe); break;
		case 0xfffc00: {
			const uint8_t before = gpip();
			if ((v & 3) == 3) g.acia_full = false;
			g.acia_ctrl = v;
			gpip_edge(before);
			update_irq();
			break;
		}
		case 0xfffc02: from_st(v); break;
		default: break;
	}
}

bool st_io_read(uint32_t a, bool word, uint32_t* v) {
	if (!io_answers(a)) {
		if (!st_ste_answers(a)) return false;
		*v = st_ste_read(a, word);
		return true;
	}
	if ((a & ~1u) == 0xff8604) {
		const uint16_t d = dma_read_data();
		*v = word ? d : a & 1 ? d & 0xff : d >> 8;
	} else if ((a & ~1u) == 0xff8606) {
		const uint16_t d = (uint16_t)(1 | (g.dma_count ? 2 : 0));
		*v = word ? d : a & 1 ? d : 0;
	} else {
		*v = word ? (uint32_t)(read8(a) << 8 | read8(a + 1)) : read8(a);
	}
	return true;
}

bool st_io_write(uint32_t a, bool word, uint32_t v) {
	if (!io_answers(a)) {
		if (!st_ste_answers(a)) return false;
		st_ste_write(a, word, v);
		return true;
	}
	if (a >= 0xff8240 && a < 0xff8260) {  // a byte goes to both halves
		// The STE shows it 2 pixels later: pictures with a color change every few
		// pixels have wrong dots otherwise.
		color_changes(access_time() + (g_ste.on ? 2 : 0));
		g.palette[(a - 0xff8240) >> 1] = (uint16_t)((word ? v : v << 8 | v) & (g_ste.on ? 0xfff : 0x777));
	} else if ((a & ~1u) == 0xff8604) {
		if (word || (a & 1)) dma_write_data((uint16_t)v);
	} else if ((a & ~1u) == 0xff8606) {
		if (!word && !(a & 1)) return true;
		if ((g.dma_mode ^ v) & 0x100) g.dma_count = g.dma_fill = g.dma_bytes = 0;
		g.dma_mode = (uint16_t)v;
	} else if (word) {
		write8(a, (uint8_t)(v >> 8));
		write8(a + 1, (uint8_t)v);
	} else {
		write8(a, (uint8_t)v);
	}
	return true;
}

// ---- The picture ----------------------------------------------------------------------------

static uint16_t rgb565(uint16_t c) {
	if (g_ste.on) {  // the fourth bit is the lowest one, and comes first
		const unsigned v = (c & 0x777u) << 1 | (c >> 3 & 0x111u), r4 = v >> 8, g4 = v >> 4 & 15, b4 = v & 15;
		return (uint16_t)((r4 << 1 | r4 >> 3) << 11 | (g4 << 2 | g4 >> 2) << 5 | (b4 << 1 | b4 >> 3));
	}
	const unsigned r = c >> 8 & 7, gr = c >> 4 & 7, b = c & 7;
	return (uint16_t)((r << 2 | r >> 1) << 11 | (gr << 3 | gr) << 5 | (b << 2 | b >> 1));
}

static uint16_t g_colors[16];
static uint16_t g_colors_of[16];  // the palette they are made from
static bool g_colors_ste;         // and the computer: the numbers mean other colors

// Two pixels at a time: their colors by both numbers, the left one's in the high bits
static uint32_t g_pairs[256];
static unsigned g_pairs_old;  // a bit for each color that isn't in them yet

static void make_colors(void) {
	for (int c = 0; c < 16; c++) {
		if (g_colors_of[c] == g.palette[c] && g_colors_ste == g_ste.on) continue;
		g_colors_of[c] = g.palette[c];
		g_colors[c] = rgb565(g.palette[c]);
		g_pairs_old |= 1u << c;
	}
	g_colors_ste = g_ste.on;
}

static void make_pairs(void) {
	for (int c = 0; c < 16; c++) {
		if (!(g_pairs_old >> c & 1)) continue;
		const uint32_t color = g_colors[c];
		for (int i = 0; i < 16; i++) {
			uint32_t* const first = &g_pairs[c << 4 | i];
			*first = (*first & 0xffff0000) | color;
			uint32_t* const second = &g_pairs[i << 4 | c];
			*second = (*second & 0xffff) | color << 16;
		}
	}
	g_pairs_old = 0;
}

// So many cycles of a line, from the beginning of a group of the memory's words
// on: 16 cycles with four words in the low resolution, 8 with two in the others
static void draw_groups(uint16_t* out, const uint16_t* p, int cycles) {
	if (g.res == 0) {
		uint32_t* two = (uint32_t*)out;
		for (int x = cycles / 16; x > 0; x--, p += 4) {
			for (int half = 8; half >= 0; half -= 8) {
				const uint32_t eight = g_planes[p[0] >> half & 255] | g_planes[p[1] >> half & 255] << 1 |
				                       g_planes[p[2] >> half & 255] << 2 | g_planes[p[3] >> half & 255] << 3;
				if (g_w == 320) {
					two[0] = g_pairs[eight >> 24];
					two[1] = g_pairs[eight >> 16 & 255];
					two[2] = g_pairs[eight >> 8 & 255];
					two[3] = g_pairs[eight & 255];
					two += 4;
				} else {
					for (int s = 28; s >= 0; s -= 4) *two++ = g_pairs[(eight >> s & 15) * 17];
				}
			}
		}
	} else {  // 640 wide; the monochrome mode doesn't exist on a color monitor
		const int step = g_w == 640 ? 1 : 2;
		for (int x = cycles / 8; x > 0; x--, p += 2) {
			for (int half = 8; half >= 0; half -= 8) {
				const uint32_t two = g_planes[p[0] >> half & 255] | g_planes[p[1] >> half & 255] << 1;
				for (int s = 28; s >= 0; s -= 4 * step) *out++ = (uint16_t)g_pairs[(two >> s & 3) * 17];
			}
		}
	}
}

// Part of a line, between two cycles, each a pixel of the low resolution. The
// memory's words come in groups, counted from where the line began to read.
static void draw_part(uint16_t* out, const uint16_t* p, int from, int to) {
	const uint16_t border = g_colors[0];
	const int wide = g_w / 320, group = g.res == 1 ? 8 : 16;  // cycles that a group lasts
	int begin = to, end = to;                                 // of the picture in this part
	if (g.video_from >= 0) {
		if (g.video_to >= 0 && g.video_to < end) end = g.video_to;
		if (end < from) end = from;
		begin = g.video_from < from ? from : g.video_from < end ? g.video_from : end;
	}
	out += (from - LEFT) * wide;
	for (int n = (begin - from) * wide; n > 0; n--) *out++ = border;
	for (int c = begin; c < end;) {
		const int at = c - g.video_from, skip = at % group;
		const uint16_t* w = p + (at - skip) / 4;
		int n = (end - c) / group * group;
		if (g_pairs_old) {  // pixel by pixel: see draw_until()
			const int half = skip & 8 ? 0 : 8;
			const uint32_t eight = g_planes[w[0] >> half & 255] | g_planes[w[1] >> half & 255] << 1 |
			                       g_planes[w[2] >> half & 255] << 2 | g_planes[w[3] >> half & 255] << 3;
			n = 8 - (skip & 7) < end - c ? 8 - (skip & 7) : end - c;
			for (int i = 0, s = 28 - 4 * (skip & 7); i < n; i++, s -= 4) out[i] = g_colors[eight >> s & 15];
		} else if (!skip && n) {
			draw_groups(out, w, n);
		} else {  // not the whole group
			uint32_t pixels[16];
			draw_groups((uint16_t*)pixels, w, group);
			n = group - skip < end - c ? group - skip : end - c;
			memcpy(out, (uint16_t*)pixels + skip * wide, (size_t)(n * wide) * 2);
		}
		out += n * wide;
		c += n;
	}
	for (int n = (to - end) * wide; n > 0; n--) *out++ = border;
}

// The words of a line as an STE moves them to the left. Without the group read
// before it, the line begins with 16 empty pixels, of which it moves out some.
// Only the groups between two cycles from its beginning are there.
static const uint16_t* scrolled(const uint16_t* p, int from, int to) {
	static uint16_t moved[ST_LINE_CYCLES / 4 + 4];
	const int n = g_ste.line_scroll, planes = g.res == 1 ? 2 : 4;
	const int first = from > 0 ? from / 16 * 4 : 0, words = to / 4 + planes;
	if (g_ste.line_prefetch) {
		for (int i = first; i < words; i++) moved[i] = (uint16_t)(p[i] << n | p[i + planes] >> (16 - n));
	} else {
		for (int i = first; i < words; i++) moved[i] = (uint16_t)((i < planes ? 0 : p[i - planes] << n) | p[i] >> (16 - n));
	}
	return moved;
}

static void draw_until(int cycle) {
	if (cycle > RIGHT) cycle = RIGHT;
	const int from = g.video_drawn, y = g.video_line - g_first_line;
	if (cycle <= from) return;
	g.video_drawn = (int16_t)cycle;
	if (!g_draw || y < 0 || y >= PICTURE_LINES) return;
	if (g_colors_ste != g_ste.on || memcmp(g_colors_of, g.palette, sizeof(g_colors_of))) make_colors();
	// Some demos set a color every few pixels. For so few the pairs aren't worth it.
	if (g_pairs_old && (cycle - from > 48 || g.res != 0 || g_w != 320)) make_pairs();
	uint16_t* out = g_frame + y * g_w;
	const uint32_t at = g.video_at & 0x3ffffe;
	const bool none = !g.video_on || at + 288 > st_ram_size;
	const uint16_t* p = st_ram + (at >> 1);
	if (!none && g_ste.line_scroll && g.video_from >= 0) p = scrolled(p, from - g.video_from, cycle - g.video_from);
	if (none) {
		for (int i = (from - LEFT) * g_w / 320; i < (cycle - LEFT) * g_w / 320; i++) out[i] = g_colors[0];
	} else if (from == LEFT && cycle == RIGHT && g.video_from == LEFT && g.video_to == RIGHT) {
		draw_groups(out, p, RIGHT - LEFT);
	} else {
		draw_part(out, p, from, cycle);
	}
}

// The shifter's beginning and end of a line depend on what the resolution and
// the frequency are at certain cycles. Programs change them there for a moment:
// the end is missed and the right border opens, and so on. How many bytes the
// line reads then is what they scroll with.
static void picture_steps(int cycle) {
	const bool high = g.res & 2, hz60 = !(g.sync & 2);
	switch (cycle) {
		case 4:
			if (high || g.video_left) g.video_from = 4;
			g.video_left = false;
			break;
		case 52:
			if (g.video_from < 0 && hz60) g.video_from = 52;
			break;
		case LEFT:
			if (g.video_from < 0 && !hz60) g.video_from = LEFT;
			break;
		case 164:
			if (high && g.video_from >= 0) g.video_to = 164;
			break;
		case 372:
			if (g.video_from >= 0 && g.video_to < 0 && hz60) g.video_to = 372;
			break;
		case RIGHT:
			if (g.video_from >= 0 && g.video_to < 0 && !hz60) g.video_to = RIGHT;
			break;
		case 464:
			if (g.video_from < 0 || g.video_to >= 0) break;
			// Without the monitor's pulse, which the high resolution prevents, it
			// goes on, and the next line has no left border
			g.video_to = high ? ST_LINE_CYCLES : 464;
			g.video_left = high;
			break;
		case 500:
		case 504: {  // whether the next line has a picture
			const int next = g.video_line + 1;
			if (next == (hz60 ? 34 : FIRST_LINE)) {
				g.video_next = true;
				if (hz60) g.video_60 = true;
			}
			if (next == (hz60 ? 234 : FIRST_LINE + PICTURE_LINES) || next == 310) g.video_next = false;
			break;
		}
		default: break;
	}
}

// The same, and what an STE takes over of its registers for the line then
static void video_step(int cycle) {
	if (!cycle) {
		g_ste.left_open = g.res & 2;
		return;
	}
	const bool began = g.video_from >= 0, ended = g.video_to >= 0;
	picture_steps(cycle);
	if (!g_ste.on) return;
	// Back from the high resolution right at cycle 4: only an STE begins then, a
	// bit later than with the usual trick. With the right border open as well a
	// line has 224 bytes, and its planes stay in order.
	if (cycle == 4 && g_ste.left_open && g.video_from < 0) g.video_from = 16;
	if (!began && g.video_from >= 0) {
		g_ste.line_scroll = g_ste.scroll;
		g_ste.line_prefetch = g_ste.prefetch;
		if (g_ste.wider && g.video_from >= 16) g.video_from -= 16;
	}
	if (!ended && g.video_to >= 0) {
		int group = g_ste.line_scroll && g_ste.line_prefetch ? (g.res == 1 ? 4 : 8) : 0;
		if (group && g.video_from == 4 && g.video_to == 464) group = 2;  // 230 bytes: part of it was read already
		g_ste.line_extra = (uint16_t)(group + g_ste.line_offset * 2);
	}
}

static void video_line_end(void) {
	if (g.video_on && g.video_from >= 0) g.video_at += (uint32_t)(g.video_to - g.video_from) / 2 + g_ste.line_extra;
	g.video_on = g.video_next;
	g.video_line_start += ST_LINE_CYCLES;
	if (++g.video_line == ST_LINES) {
		g.video_line = 0;
		g.video_at = picture_base();
	}
	g.video_cycle = 0;
	g.video_from = g.video_to = -1;
	g.video_drawn = LEFT;
}

static int16_t STEPS[] = {0, 4, 52, LEFT, 164, 372, RIGHT, 464, 504, INT16_MAX};
static uint8_t g_next_step[ST_LINE_CYCLES / 4 + 1];  // the first one from a cycle on, by the cycle / 4

void st_find_steps(void) {
	STEPS[8] = g_ste.on ? 500 : 504;
	for (int i = 0, c = 0; c <= ST_LINE_CYCLES; c += 4) {
		while (STEPS[i] < c) i++;
		g_next_step[c / 4] = (uint8_t)i;
	}
}

// Goes on to a time, with the registers as they are. What is changed at a cycle
// counts at that cycle. A line is drawn when it ends. Before that it only has to
// be when something is about to change, not when a program looks where the
// picture is: Xenon II does that all the time while it waits.
static void video_steps(int64_t t, bool draw) {
	if (g_more.mono) return;  // draw_mono()
	while (true) {
		const int64_t left = t - g.video_line_start;
		const int to = left >= ST_LINE_CYCLES ? ST_LINE_CYCLES : (int)left;
		if (to <= g.video_cycle && to < ST_LINE_CYCLES) {
			if (draw) draw_until(g.video_cycle);
			return;
		}
		for (int i = g_next_step[(g.video_cycle + 3) / 4]; STEPS[i] < to; i++) video_step(STEPS[i]);
		g.video_cycle = to;
		if (draw || to == ST_LINE_CYCLES) draw_until(to);
		if (to < ST_LINE_CYCLES) return;
		video_line_end();
	}
}

static void video_until(int64_t t) {
	video_steps(t, true);
}

// A pixel is on the screen this long after its cycle, when its words have gone
// through the shifter. What color a number has is only looked up then, so a new
// color shows on pixels that were read before it. Pictures with more than 16
// colors count on it.
#define COLOR_DELAY 30

static void color_changes(int64_t t) {
	if (g_more.mono) return;
	video_steps(t, false);
	draw_until(g.video_cycle - COLOR_DELAY);
}

// The monochrome monitor's picture, whole, as the memory is when its last line
// has been shown. There is nothing to change in the middle of it but the memory.
static void draw_mono(void) {
	const uint32_t at = g.video_at & 0x3ffffe, line = mono_line_bytes();
	if (at + MONO_PICTURE_LINES * line > st_ram_size) {
		memset(g_mono_frame, 0, MONO_PICTURE_LINES * MONO_LINE_BYTES);
		return;
	}
	const uint16_t flip = g.palette[0] & 1 ? 0xffff : 0;  // color 0's lowest bit: whether a 0 is white
	const uint16_t* p = st_ram + (at >> 1);
	if (line == MONO_LINE_BYTES) {
		for (int i = 0; i < MONO_PICTURE_LINES * MONO_LINE_BYTES / 2; i++) g_mono_frame[i] = p[i] ^ flip;
		return;
	}
	uint16_t* out = g_mono_frame;
	const int n = g_ste.scroll;
	for (int y = 0; y < MONO_PICTURE_LINES; y++, p += line / 2)
		for (int x = 0; x < MONO_LINE_BYTES / 2; x++)
			*out++ = (uint16_t)(n ? p[x] << n | p[x + 1] >> (16 - n) : p[x]) ^ flip;
}

// ---- Running ---------------------------------------------------------------------------------

static void run_until(int64_t end) {
	while (g.now < end) {
		int64_t to = end;
		for (int i = 0; i < 4; i++) {
			if (timer_runs(&g.timer[i]) && (g.ier & (1u << TIMER_CHANNEL[i])) && g.timer[i].at < to) to = g.timer[i].at;
		}
		if (g.out_head != g.out_tail && g.out_next < to) to = g.out_next;
		if (g.fdc_next < to) to = g.fdc_next;
		if (g_ste_next < to) to = g_ste_next;
		if (to > g.now) {
			update_irq();
			g_cpu_runs = true;
			const int used = st_cpu_run((int)(to - g.now + 3) & ~3);  // the CPU's memory cycles are every 4
			g.now += used;
			st_cpu_done();
			g_cpu_runs = false;
		}
		timers_due();
		keyboard_due();
		fdc_due();
		if (g.now >= g_ste_next) st_ste_due();
	}
}

// The sound of a picture. What the STE plays from memory is read line by line,
// since programs write behind the place that it is at.
static void sound_end(void) {
	psg_until(g.line_start);
	if (!g_ste.on) return;
	st_ste_sound_until(g.line_start);
	st_ste_sound_mix(g_audio, g_audio_n);
}

static void run_mono_frame(void) {
	g.video_at = picture_base();
	for (g.line = 0; g.line < MONO_LINES; g.line++) {
		if (g.line) {
			g.hbl = true;
		} else {
			run_until(g.line_start + 64);
			g.vbl = true;
		}
		if (g.line >= MONO_FIRST_LINE && g.line < MONO_FIRST_LINE + MONO_PICTURE_LINES) {
			run_until(g.line_start + MONO_PICTURE_CYCLES + TIMER_B_AFTER);
			timer_b_event();
		}
		run_until(g.line_start + MONO_LINE_CYCLES);
		g.line_start += MONO_LINE_CYCLES;
		if (g_ste.on) st_ste_sound_until(g.line_start);
		if (g.line == MONO_FIRST_LINE + MONO_PICTURE_LINES - 1 && g_draw) draw_mono();
	}
	sound_end();
}

void st_run_frame(bool draw) {
	g_audio_n = 0;
	g_draw = draw;
	if (g_ste.on) st_ste_sound_begin(g.psg_at, g.psg_frac, g_rate);
	if (g_more.mono) return run_mono_frame();
	const uint16_t w = g.res == 1 ? 640 : 320;
	if (w != g_w) {
		g_w = w;
		memset(g_frame, 0, FRAME_SIZE);
	}
	// A program that stays at 60 Hz has its picture higher up; one that only
	// opens the top border is at 50 Hz again soon.
	g_first_line = g.video_60 && !(g.sync & 2) ? 34 : FIRST_LINE;
	g.video_60 = false;
	for (g.line = 0; g.line < ST_LINES; g.line++) {
		if (g.line)
			g.hbl = true;
		else
			run_until(g.line_start + (g_ste.on ? 68 : 64));
		if (!g.line) g.vbl = true;
		// Also if timer B isn't counting yet: Turrican starts it again just after
		// the beginning of a line, which counts then
		if (g.video_on) {
			run_until(g.line_start + RIGHT + 4);
			video_until(g.line_start + RIGHT + 4);
			const int end = g.video_to >= 0 ? g.video_to : 464;
			run_until(g.line_start + (end > RIGHT ? end : RIGHT) + TIMER_B_AFTER);
			timer_b_event();
		}
		run_until(g.line_start + ST_LINE_CYCLES);
		g.line_start += ST_LINE_CYCLES;
		if (g_ste.on) st_ste_sound_until(g.line_start);
		video_until(g.line_start);
	}
	sound_end();
}

void st_frame_size(uint16_t* w, uint16_t* h) {
	*w = g_more.mono ? 640 : g_w;
	*h = g_more.mono ? MONO_PICTURE_LINES : PICTURE_LINES;
}

const uint16_t* st_frame(uint16_t* w, uint16_t* h) {
	st_frame_size(w, h);
	if (g_more.mono) {
		// Pairs of pixels, the left one's bit is the high one
		static const uint32_t PAIRS[4] = {0, 0xffff0000, 0x0000ffff, 0xffffffff};
		uint32_t* out = (uint32_t*)g_frame;
		for (int i = 0; i < MONO_PICTURE_LINES * MONO_LINE_BYTES / 2; i++)
			for (int s = 14; s >= 0; s -= 2) *out++ = PAIRS[g_mono_frame[i] >> s & 3];
	}
	return g_frame;
}

uint16_t* st_frame_1bit(void) {
	return g_more.mono ? g_mono_frame : NULL;
}

uint32_t st_audio(int16_t* out, uint32_t cap) {
	const uint32_t n = g_audio_n < cap ? g_audio_n : cap;
	memcpy(out, g_audio, n * sizeof(*out));
	return n;
}

// The 68000's RESET instruction, and part of a reset
void st_reset_devices(void) {
	g.ier = g.ipr = g.isr = g.imr = 0;
	g.aer = g.ddr = g.vr = g.tcdcr = g.gpip_out = 0;
	memset(g.timer, 0, sizeof(g.timer));
	memset(g.psg, 0, sizeof(g.psg));
	g.psg[7] = 0xff;
	g.psg[14] = 0xff;
	g.sync = 2;  // 50 Hz, as TOS sets it at once
	g.res = 0;
	g.acia_ctrl = 0;
	g.acia_full = false;
	g.fdc_irq = false;
	g.fdc_next = NEVER;
	g.fdc_status = 0;
	g.fdc_type1 = true;
	g.dma_count = g.dma_fill = g.dma_bytes = 0;
	st_ste_reset();
}

static void poke32(uint32_t a, uint32_t v) {
	st_ram[a >> 1] = v >> 16;
	st_ram[(a >> 1) + 1] = (uint16_t)v;
}

void st_reset(void) {
	memset(&g, 0, sizeof(g));
	g_more.head_b = 0;
	g_more.disk_from_b = 0;
	st_reset_devices();
	keyboard_reset();
	st_find_steps();
	g.noise = 1;
	g.random = 1;
	g.fdc_dir = 1;
	g.video_from = g.video_to = -1;
	g.video_drawn = LEFT;
	memset(st_ram, 0, st_ram_size);
	memset(g_frame, 0, FRAME_SIZE);
	memset(g_mono_frame, 0, MONO_PICTURE_LINES * MONO_LINE_BYTES);
	g_audio_n = 0;
	for (int i = 0; i < 4; i++) st_ram[i] = st_rom[i];
	// What TOS leaves after it has measured the memory, so that it doesn't. The
	// test needs a memory controller that maps the banks as it is told.
	g.mmu = st_ram_size > 0x200000 ? 0x0a : st_ram_size > 0x100000 ? 0x08 : st_ram_size > 0x80000 ? 0x05 : 0x04;
	poke32(0x420, 0x752019f3);
	poke32(0x43a, 0x237698aa);
	poke32(0x51a, 0x5555aaaa);
	poke32(0x42e, st_ram_size);
	st_ram[0x424 >> 1] = (uint16_t)(g.mmu << 8);
	st_cpu_reset();
	st_cpu_run(0);
}

// TOS 1.06 and 1.62 give a hard disk at the DMA port 10 s from the start to run
// up. There is none, drive C works without it, so they need not wait.
static void shorten_wait(uint16_t* rom, size_t words) {
	static const uint16_t WAIT[] = {0x223c, 0, 2000, 0x92b9, 0, 0x04ba};  // move.l #2000,d1; sub.l $4ba,d1
	const size_t n = sizeof(WAIT) / sizeof(WAIT[0]);
	if (rom[1] != 0x0106 && rom[1] != 0x0162) return;
	for (size_t i = 0; i + n <= words; i++)
		if (!memcmp(rom + i, WAIT, sizeof(WAIT))) rom[i + 2] = 10;  // in 1/200 s: the least that TOS waits
}

static bool set_tos(const uint8_t* tos, size_t size) {
	if (size < 0x20000 || size > 0x100000) return false;
	const uint32_t base = (uint32_t)tos[8] << 24 | tos[9] << 16 | tos[10] << 8 | tos[11];
	if (base != 0xfc0000 && base != 0xe00000) return false;
	size &= ~(size_t)1;
	if (base == 0xfc0000 && size > 0x30000) size = 0x30000;  // the hardware begins above it
	uint16_t* rom = malloc(size);
	if (!rom) return false;
	for (size_t i = 0; i < size; i += 2) rom[i >> 1] = (uint16_t)(tos[i] << 8 | tos[i + 1]);
	shorten_wait(rom, size >> 1);
	free(st_rom);
	st_rom = rom;
	st_rom_base = base;
	st_rom_size = (uint32_t)size;
	return true;
}

bool st_change_tos(const uint8_t* tos, size_t size) {
	if (!st_ram || !set_tos(tos, size)) return false;
	st_reset();
	return true;
}

void st_set_monitor(bool mono) {
	g_more.mono = mono;
	st_reset();
}

void st_set_model(bool ste) {
	g_ste.on = ste;
	st_reset();
}

bool st_start(const st_config_t* c) {
	st_stop();
	g_ste.on = c->ste;
	g_more.mono = c->mono;
	if (!set_tos(c->tos, c->tos_size)) return false;
	st_ram_size = c->ram_size;
	st_ram = malloc(st_ram_size);
	g_frame = malloc(FRAME_SIZE);
	g_mono_frame = malloc(MONO_PICTURE_LINES * MONO_LINE_BYTES);
	if (!st_ram || !g_frame || !g_mono_frame || !st_cpu_init()) return st_stop(), false;
	g_rate = c->sample_rate;
	for (int i = 0; i < 256; i++) {
		g_planes[i] = 0;
		for (int b = 0; b < 8; b++)
			if (i & 1 << b) g_planes[i] |= 1u << (4 * b);
	}
	for (int i = 0; i < 32; i++) g_volume[i] = i ? (int32_t)(10000 * pow(2, (i - 31) / 4.0)) : 0;
	st_reset();
	return true;
}

void st_stop(void) {
	st_cpu_free();
	free(st_ram);
	free(st_rom);
	free(g_frame);
	free(g_mono_frame);
	st_ram = st_rom = g_frame = g_mono_frame = NULL;
	st_ram_size = st_rom_size = 0;
	g_disk[0] = g_disk[1] = NULL;
}

st_more_t st_more(void) {
	return g_more;
}

void st_set_more(const st_more_t* m) {
	if (m->mono != g_more.mono) {  // no picture from the last time with this monitor
		memset(g_frame, 0, FRAME_SIZE);
		memset(g_mono_frame, 0, MONO_PICTURE_LINES * MONO_LINE_BYTES);
	}
	g_more = *m;
	if (g_more.head_b >= ST_DISK_TRACKS) g_more.head_b = 0;
}

static bool is_near(int64_t t) {
	return t > g.now - ST_CLOCK && t < g.now + ST_CLOCK;
}

// Whether what a state file holds can be used as it is: everything that is an
// index or a size, and the times that are caught up with step by step. The file
// may be damaged.
static bool state_is_usable(void) {
	if (g.now < 0 || g.now >> 50) return false;
	if (!is_near(g.line_start) || !is_near(g.psg_at)) return false;
	for (int i = 0; i < 4; i++) {
		const mfp_timer_t* t = &g.timer[i];
		if (t->mode > 15) return false;
		// One whose interrupt is off may be far behind: timer_catch_up() divides
		if (timer_runs(t) && g.ier & (1u << TIMER_CHANNEL[i]) && (!is_near(t->at) || !is_near(t->next / UNITS))) return false;
	}
	// Sectors are read in pieces of 16 bytes. Before the first one, fdc_at is the last command's
	if ((g.fdc_cmd & 0xe0) == 0x80 && g.fdc_step && g.fdc_at % 16) return false;
	return g.head_track < ST_DISK_TRACKS && g.dma_fill < 16 && g.fdc_at >= 0 &&
	       (!g.cmd_len || (g.cmd_len < g.cmd_need && g.cmd_need <= sizeof(g.cmd))) &&  //
	       g.env_step >= 0 && g.env_step < 96 && g.res < 4 &&                           //
	       g.video_line >= 0 && g.video_line < ST_LINES &&                              //
	       g.video_cycle >= 0 && g.video_cycle <= ST_LINE_CYCLES &&                     //
	       g.video_from >= -1 && g.video_from <= ST_LINE_CYCLES &&                      //
	       g.video_to >= -1 && g.video_to <= ST_LINE_CYCLES &&                          //
	       g.video_drawn >= LEFT && g.video_drawn <= RIGHT;
}

bool st_state(st_io_t io, void* ctx, bool load) {
	const size_t n = st_cpu_context(NULL, false);
	void* cpu = malloc(n);
	if (!cpu) return false;
	if (!load) st_cpu_context(cpu, false);
	bool ok = io(ctx, cpu, n) && io(ctx, &g, sizeof(g)) && io(ctx, st_ram, st_ram_size);
	if (ok && load) ok = state_is_usable() && st_cpu_context_usable(cpu);
	// Stands still with the monochrome monitor. Between frames it is the same time.
	if (ok && load && !is_near(g.video_line_start)) g.video_line_start = g.line_start;
	if (ok && load) st_cpu_context(cpu, true);
	free(cpu);
	return ok;
}
