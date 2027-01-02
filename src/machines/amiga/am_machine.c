// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The Amiga 500's custom chips, CIAs and floppy drive.
//
// A picture runs line by line. The CPU runs up to the next event of the copper,
// the blitter or a timer. What is written to the registers of the display is
// noted with its place in the line, and the line is drawn when it is over.

#include <stdlib.h>
#include <string.h>

#include "machines/amiga/am.h"
#include "machines/amiga/am_hard.h"

enum {
	LINE_CC = 227,  // color clocks
	LINE_CYCLES = LINE_CC * 2,
	FIRST_LINE = 28,
	FIRST_X = 109,  // in low resolution pixels; a window usually begins at 129
	SPACE = 512,    // low resolution pixels of a line, seen or not
	CHIP_BYTES = 512 * 1024,
	SLOW_BYTES = 512 * 1024,
	ROM_BYTES = 512 * 1024,
};
#define CHIP_MASK (CHIP_BYTES - 1)

// Registers
enum {
	DSKPTH = 0x020, DSKLEN = 0x024, COPCON = 0x02e, BLTCON0 = 0x040, BLTCON1 = 0x042, BLTAFWM = 0x044, BLTALWM = 0x046,
	BLTCPTH = 0x048, BLTBPTH = 0x04c, BLTAPTH = 0x050, BLTDPTH = 0x054, BLTSIZE = 0x058, BLTCMOD = 0x060,
	BLTBMOD = 0x062, BLTAMOD = 0x064, BLTDMOD = 0x066, BLTCDAT = 0x070, BLTBDAT = 0x072, BLTADAT = 0x074, DSKSYNC = 0x07e,
	COP1LCH = 0x080, COP2LCH = 0x084, COPJMP1 = 0x088, COPJMP2 = 0x08a, DIWSTRT = 0x08e, DIWSTOP = 0x090, DDFSTRT = 0x092,
	DDFSTOP = 0x094, DMACON = 0x096, CLXCON = 0x098, INTENA = 0x09a, INTREQ = 0x09c, ADKCON = 0x09e, AUD0 = 0x0a0,
	BPL1PTH = 0x0e0,
	BPLCON0 = 0x100, BPLCON1 = 0x102, BPLCON2 = 0x104, BPL1MOD = 0x108, BPL2MOD = 0x10a, SPR0PTH = 0x120, SPR0POS = 0x140,
	COLOR00 = 0x180,
};
enum { DMA_SPR = 0x20, DMA_DSK = 0x10, DMA_BLT = 0x40, DMA_COP = 0x80, DMA_BPL = 0x100, DMA_ALL = 0x200, DMA_NASTY = 0x400 };
enum { INT_DSKBLK = 1 << 1, INT_PORTS = 1 << 3, INT_VERTB = 1 << 5, INT_BLIT = 1 << 6, INT_AUD0 = 1 << 7, INT_DSKSYN = 1 << 12, INT_EXTER = 1 << 13 };

static uint16_t g_reg[0x100];  // what was written last, by address / 2
#define REG(a) g_reg[(a) >> 1]
static uint16_t g_dmacon, g_intena, g_intreq, g_adkcon;
static int64_t g_base;   // the cycles up to this line
static int g_cycle;      // of the line, when the CPU's run began
static bool g_running;   // the CPU
static int g_line, g_lines;
static bool g_long;  // the picture has 313 lines
static bool g_overlay;

static int now(void) {
	return g_cycle + (g_running ? am_cpu_elapsed() : 0);
}

static bool dma(unsigned bits) {
	return (g_dmacon & (bits | DMA_ALL)) == (bits | DMA_ALL);
}

static inline uint16_t chip(uint32_t a) {
	return am_chip[(a & CHIP_MASK) >> 1];
}

static uint32_t pointer(unsigned reg) {
	return ((uint32_t)REG(reg) << 16 | REG(reg + 2)) & CHIP_MASK & ~1u;
}

static void set_pointer(unsigned reg, uint32_t v) {
	REG(reg) = (uint16_t)(v >> 16);
	REG(reg + 2) = (uint16_t)v;
}

// ---- Interrupts ---------------------------------------------------------------------

static void update_irq(void) {
	static const uint8_t LEVEL[14] = {1, 1, 1, 2, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6};
	const unsigned on = g_intena & 0x4000 ? g_intena & g_intreq & 0x3fff : 0;
	am_cpu_irq(on ? LEVEL[31 - __builtin_clz(on)] : 0);
	if (on && g_running) am_cpu_cut();
}

static void interrupt(unsigned bits) {
	g_intreq |= bits;
	update_irq();
}

int am_int_ack(int level) {
	(void)level;
	return -1;  // autovector
}

static void set_clear(uint16_t* r, unsigned v) {
	if (v & 0x8000) *r |= v & 0x7fff;
	else *r &= (uint16_t)~v;
}

// ---- Input --------------------------------------------------------------------------

static unsigned g_joy;
static uint8_t g_mouse_x, g_mouse_y;
static bool g_left, g_right;
static uint8_t g_keys[32];
static unsigned g_key_in, g_key_out;
static int g_key_wait;  // lines until the next one

void am_joystick(unsigned directions) {
	g_joy = directions;
}

void am_mouse(int dx, int dy, bool left, bool right) {
	g_mouse_x += (uint8_t)dx;
	g_mouse_y += (uint8_t)dy;
	g_left = left;
	g_right = right;
}

void am_key(unsigned code, bool down) {
	if (g_key_in - g_key_out < sizeof(g_keys)) g_keys[g_key_in++ % sizeof(g_keys)] = (uint8_t)(code << 1 | !down);
}

static unsigned joystick_counters(void) {
	const bool u = g_joy & AM_UP, d = g_joy & AM_DOWN, l = g_joy & AM_LEFT, r = g_joy & AM_RIGHT;
	return (unsigned)l << 9 | (unsigned)(u != l) << 8 | (unsigned)r << 1 | (unsigned)(d != r);
}

// ---- Floppy drive -------------------------------------------------------------------

enum { TRACK_WORDS = AM_TRACK_WORDS, SECTOR_WORDS = 544 };
static struct {
	uint8_t* disk;
	int cylinder;
	bool motor, selected, changed;
} g_drive[2];  // DF0 and DF1
static bool g_second;      // there is a DF1
static int g_side;
static uint16_t* g_track;  // as it is on the disk, in MFM
static int g_track_number = -1, g_track_drive;
static int g_disk_place;       // the word under the head
static int g_turn;             // pictures since the index
static int g_disk_left;        // words that the DMA still wants
static bool g_disk_read, g_input_read;  // in this picture
static bool g_disk_wait_sync;
static bool g_disk_writing;    // the DMA writes
static bool g_track_written;   // g_track has what isn't in the image yet
static bool g_disk_armed;      // DSKLEN has to be written twice
static uint16_t g_disk_word;
static int g_disk_seen;        // bytes of g_disk_word that DSKBYTR gave

static uint16_t* encode(uint16_t* to, const uint8_t* data, int bytes, uint32_t* sum) {
	uint16_t before = to[-1];
	for (int half = 1; half >= 0; half--) {  // the odd bits, then the even ones
		for (int i = 0; i < bytes; i += 2) {
			const unsigned bits = (unsigned)(data[i] << 8 | data[i + 1]) >> half & 0x5555;
			const unsigned clock = ~(bits << 1 | bits >> 1 | (before & 1u) << 15) & 0xaaaa;
			*to++ = before = (uint16_t)(bits | clock);
			if (sum) *sum ^= (uint32_t)bits << (i & 2 ? 0 : 16);
		}
	}
	return to;
}

static uint16_t* encode_sum(uint16_t* to, uint32_t sum) {
	const uint8_t b[4] = {(uint8_t)(sum >> 24), (uint8_t)(sum >> 16), (uint8_t)(sum >> 8), (uint8_t)sum};
	return encode(to, b, 4, NULL);
}

static uint32_t decode_long(const uint16_t* p, int half, uint32_t* sum) {
	uint32_t v = 0;
	for (int i = 0; i < 2; i++) {
		const unsigned odd = p[i] & 0x5555, even = p[i + half] & 0x5555;
		v = v << 16 | odd << 1 | even;
		if (sum) *sum ^= (uint32_t)(odd ^ even) << (i ? 0 : 16);
	}
	return v;
}

// Puts the sectors of the written track into the image. An image has room for
// AmigaDOS's sectors only: anything else is gone when the head leaves the track.
static void keep_track(void) {
	if (!g_track_written) return;
	g_track_written = false;
	uint8_t* const disk = g_drive[g_track_drive].disk;
	if (!disk || g_track_number < 0 || g_track_number >= AM_TRACKS) return;
	uint8_t* const to = disk + g_track_number * AM_TRACK_SIZE;
	uint16_t s[SECTOR_WORDS];
	bool asked = false;
	for (int i = 0; i < TRACK_WORDS; i++) {
		if (g_track[i] != 0x4489 || g_track[(i + 1) % TRACK_WORDS] == 0x4489) continue;
		for (int k = 0; k < SECTOR_WORDS - 4; k++) s[k] = g_track[(i + 1 + k) % TRACK_WORDS];
		uint32_t sum = 0;
		const uint32_t info = decode_long(s, 2, &sum);
		for (int k = 0; k < 8; k += 2) decode_long(s + 4 + k, 8, &sum);
		const unsigned sector = info >> 8 & 0xff;
		if (info >> 16 != (0xff00u | (unsigned)g_track_number) || sector >= 11 || decode_long(s + 20, 2, NULL) != sum) continue;
		sum = 0;
		uint8_t data[512];
		for (int k = 0; k < 256; k += 2) {
			const uint32_t v = decode_long(s + 28 + k, 256, &sum);
			for (int b = 0; b < 4; b++) data[k * 2 + b] = (uint8_t)(v >> (24 - b * 8));
		}
		if (decode_long(s + 24, 2, NULL) != sum || !memcmp(to + sector * 512, data, 512)) continue;
		if (!asked && !am_disk_write(g_track_drive, g_track_number)) return;
		asked = true;
		memcpy(to + sector * 512, data, 512);
	}
}

static void load_track(int drive) {
	const int number = g_drive[drive].cylinder * 2 + g_side;
	if (number == g_track_number && drive == g_track_drive) return;
	keep_track();
	g_track_number = number;
	g_track_drive = drive;
	for (int i = 0; i < TRACK_WORDS; i++) g_track[i] = 0xaaaa;
	const uint8_t* const disk = g_drive[drive].disk;
	if (!disk || number >= 160) return;
	for (int s = 0; s < 11; s++) {
		uint16_t* p = g_track + 2 + s * SECTOR_WORDS;
		*p++ = 0xaaaa;
		*p++ = 0xaaaa;
		*p++ = 0x4489;
		*p++ = 0x4489;
		const uint8_t info[4] = {0xff, (uint8_t)number, (uint8_t)s, (uint8_t)(11 - s)};
		static const uint8_t label[16];
		uint32_t sum = 0;
		p = encode(p, info, 4, &sum);
		p = encode(p, label, 16, &sum);
		p = encode_sum(p, sum);
		sum = 0;
		encode(p + 4, disk + (number * 11 + s) * 512, 512, &sum);
		p = encode_sum(p, sum);
		if (p[-1] & 1) p[0] &= 0x7fff;
	}
}

void am_insert(int drive, uint8_t* adf) {
	if (drive == g_track_drive) {
		keep_track();
		g_track_number = -1;
	}
	g_drive[drive].disk = adf;
	g_drive[drive].changed = true;
}

void am_second_drive(bool there) {
	if (!there) {
		am_insert(1, NULL);
		g_drive[1].motor = g_drive[1].selected = false;
	}
	g_second = there;
}

bool am_has_second_drive(void) {
	return g_second;
}

static bool turns(int drive) {
	return g_drive[drive].motor && g_drive[drive].selected;
}

// Two words pass the head in every line
static void disk_line(void) {
	const int drive = turns(0) && g_drive[0].disk ? 0 : 1;
	if (!turns(drive) || !g_drive[drive].disk) {
		// The DMA goes on writing when the disk is taken out, or the rest would
		// get onto the next one
		if (!g_disk_writing || !g_disk_left || !dma(DMA_DSK)) return;
		const int n = g_disk_left < 2 ? g_disk_left : 2;
		set_pointer(DSKPTH, pointer(DSKPTH) + (uint32_t)n * 2);
		if (!(g_disk_left -= n)) interrupt(INT_DSKBLK);
		return;
	}
	load_track(drive);
	for (int i = 0; i < 2; i++) {
		if (++g_disk_place >= TRACK_WORDS) {
			g_disk_place = 0;
		}
		const bool second = g_disk_word == REG(DSKSYNC);
		g_disk_word = g_track[g_disk_place];
		g_disk_seen = 0;
		const bool sync = g_disk_word == REG(DSKSYNC);
		if (sync) interrupt(INT_DSKSYN);
		if (!g_disk_left || !dma(DMA_DSK)) continue;
		if (g_disk_wait_sync) {
			// A sector has two of them. Who begins with the second one misses the
			// sector, which loaders without a check don't notice. It is rare on a real
			// drive, but here every turn takes the same time, and it comes again.
			if (sync && !second) g_disk_wait_sync = false;
			continue;
		}
		const uint32_t a = pointer(DSKPTH);
		g_disk_read = true;
		if (g_disk_writing) {
			g_track[g_disk_place] = am_chip[a >> 1];
			g_track_written = true;
		} else {
			am_chip[a >> 1] = g_disk_word;
		}
		set_pointer(DSKPTH, a + 2);
		if (!--g_disk_left) {
			keep_track();
			interrupt(INT_DSKBLK);
		}
	}
}

static void start_disk(unsigned v) {
	keep_track();  // a write may end early
	if (!(v & 0x8000)) {
		g_disk_armed = false;
		g_disk_left = 0;
		return;
	}
	if (!g_disk_armed) {
		g_disk_armed = true;
		return;
	}
	g_disk_armed = false;
	g_disk_left = v & 0x3fff;
	g_disk_writing = v & 0x4000;
	if (!g_disk_left) {
		interrupt(INT_DSKBLK);
		return;
	}
	g_disk_wait_sync = !g_disk_writing && (g_adkcon & 0x400);
}

static unsigned disk_byte(void) {
	unsigned v = g_disk_left && dma(DMA_DSK) ? 0x4000 : 0;
	if (g_disk_word == REG(DSKSYNC)) v |= 0x1000;
	const int there = now() >= LINE_CYCLES / 4 ? 2 : 1;
	if ((turns(0) || turns(1)) && g_disk_seen < there) {
		v |= 0x8000;
		g_disk_seen++;
	}
	return v | (g_disk_seen < 2 ? g_disk_word >> 8 : g_disk_word & 0xff);
}

static void drive_control(unsigned before, unsigned v) {
	g_side = !(v & 0x04);
	for (int d = 0; d <= g_second; d++) {
		const bool was = g_drive[d].selected;
		g_drive[d].selected = !(v & (0x08u << d));
		if (!g_drive[d].selected) continue;
		if (!was) g_drive[d].motor = !(v & 0x80);
		if (!(before & 1) || (v & 1)) continue;
		if (v & 2) {
			if (g_drive[d].cylinder > 0) g_drive[d].cylinder--;
		} else if (g_drive[d].cylinder < 82) {
			g_drive[d].cylinder++;
		}
		if (g_drive[d].disk) g_drive[d].changed = false;
	}
}

// While its motor is off, an external drive says what it is with the line that else
// means "ready": always low is one for 880 KB. The built-in drive has no such number.
static unsigned drive_status(void) {
	unsigned v = 0x3c;
	for (int d = 0; d <= g_second; d++) {
		if (!g_drive[d].selected) continue;
		const bool disk = g_drive[d].disk, ready = g_drive[d].motor ? disk : d > 0;
		v &= (g_drive[d].changed ? 0 : 0x04u) | (disk ? 0x08u : 0) | (g_drive[d].cylinder ? 0x10u : 0) | (ready ? 0 : 0x20u);
	}
	return v;
}

// ---- CIAs ---------------------------------------------------------------------------

typedef struct {
	uint16_t latch, count;
	uint8_t control;
} timer_cia_t;

typedef struct {
	timer_cia_t timer[2];
	uint8_t port[2], direction[2], serial, flags, mask;
	uint32_t tod, tod_latch, alarm;
	bool tod_latched, tod_stopped;
	int64_t ticks;  // up to which the timers have run
} cia_t;
static cia_t g_cia[2];  // A, B

static void cia_irq(int n) {
	if (g_cia[n].flags & g_cia[n].mask & 0x1f) {
		g_cia[n].flags |= 0x80;
		interrupt(n ? INT_EXTER : INT_PORTS);
	}
}

static void cia_flag(int n, unsigned bit) {
	g_cia[n].flags |= (uint8_t)bit;
	cia_irq(n);
}

// Returns how often it got below zero
static int64_t count_down(timer_cia_t* t, int64_t n) {
	if (n <= t->count) {
		t->count -= (uint16_t)n;
		return 0;
	}
	n -= t->count + 1;
	t->count = t->latch;
	if (t->control & 8) {  // once
		t->control &= 0xfe;
		return 1;
	}
	const int64_t period = (int64_t)t->latch + 1;
	t->count = (uint16_t)(t->latch - n % period);
	return 1 + n / period;
}

static void cia_sync(int n) {
	cia_t* c = &g_cia[n];
	const int64_t t = (g_base + now()) / 10;
	const int64_t passed = t - c->ticks;
	if (passed <= 0) return;
	c->ticks = t;
	int64_t a = 0;
	unsigned flags = 0;
	if ((c->timer[0].control & 0x21) == 1 && (a = count_down(&c->timer[0], passed))) flags |= 1;
	if (c->timer[1].control & 1) {
		const unsigned from = c->timer[1].control >> 5 & 3;
		const int64_t count = from == 0 ? passed : from >= 2 ? a : 0;
		if (count && count_down(&c->timer[1], count)) flags |= 2;
	}
	if (flags) cia_flag(n, flags);
}

static int cia_next(void) {  // cycles until a timer's interrupt
	int64_t next = LINE_CYCLES;
	for (int n = 0; n < 2; n++) {
		const cia_t* c = &g_cia[n];
		for (int i = 0; i < 2; i++) {
			if ((c->timer[i].control & (i ? 0x61 : 0x21)) != 1 || !(c->mask & (1 << i))) continue;
			const int64_t left = (c->ticks + c->timer[i].count + 1) * 10 - g_base - g_cycle;
			if (left < next) next = left;
		}
	}
	return next < 2 ? 2 : (int)next;
}

static void cia_tod(int n) {
	cia_t* c = &g_cia[n];
	if (c->tod_stopped) return;
	c->tod = (c->tod + 1) & 0xffffff;
	if (c->tod == c->alarm) cia_flag(n, 4);
}

static void set_overlay(bool on) {
	g_overlay = on;
	am_chip_size = on ? 0 : CHIP_BYTES;
}

static unsigned cia_read(int n, unsigned r) {
	cia_t* c = &g_cia[n];
	cia_sync(n);
	switch (r) {
		case 0: {
			unsigned in = 0xff;
			if (n == 0) g_input_read = true;
			if (n == 0) in = 0x03 | drive_status() | (g_left ? 0 : 0x40u) | (g_joy & AM_FIRE ? 0 : 0x80u);
			return (c->port[0] & c->direction[0]) | (in & ~c->direction[0] & 0xffu);
		}
		case 1: return (c->port[1] & c->direction[1]) | (~c->direction[1] & 0xffu);
		case 2:
		case 3: return c->direction[r - 2];
		case 4:
		case 6: return c->timer[(r - 4) / 2].count & 0xff;
		case 5:
		case 7: return c->timer[(r - 4) / 2].count >> 8;
		case 8: {
			const uint32_t v = c->tod_latched ? c->tod_latch : c->tod;
			c->tod_latched = false;
			return v & 0xff;
		}
		case 9: return (c->tod_latched ? c->tod_latch : c->tod) >> 8 & 0xff;
		case 10:
			if (!c->tod_latched) c->tod_latch = c->tod;
			c->tod_latched = true;
			return c->tod_latch >> 16;
		case 12: return c->serial;
		case 13: {
			const unsigned v = c->flags;
			c->flags = 0;
			return v;
		}
		case 14:
		case 15: return c->timer[r - 14].control;
		default: return 0xff;
	}
}

static void cia_write(int n, unsigned r, unsigned v) {
	cia_t* c = &g_cia[n];
	cia_sync(n);
	switch (r) {
		case 0:
		case 2: {
			if (r) c->direction[0] = (uint8_t)v;
			else c->port[0] = (uint8_t)v;
			if (n == 0) set_overlay((c->port[0] | ~c->direction[0]) & 1);
			break;
		}
		case 1:
		case 3: {
			const unsigned before = (c->port[1] | ~c->direction[1]) & 0xffu;
			if (r == 3) c->direction[1] = (uint8_t)v;
			else c->port[1] = (uint8_t)v;
			if (n == 1) drive_control(before, (c->port[1] | ~c->direction[1]) & 0xffu);
			break;
		}
		case 4:
		case 6: {
			timer_cia_t* t = &c->timer[(r - 4) / 2];
			t->latch = (uint16_t)((t->latch & 0xff00) | v);
			break;
		}
		case 5:
		case 7: {
			timer_cia_t* t = &c->timer[(r - 4) / 2];
			t->latch = (uint16_t)((t->latch & 0xff) | v << 8);
			if (t->control & 8) {  // once: this starts it
				t->count = t->latch;
				t->control |= 1;
			} else if (!(t->control & 1)) {
				t->count = t->latch;
			}
			break;
		}
		case 8:
		case 9:
		case 10: {
			const unsigned shift = (r - 8) * 8;
			uint32_t* to = c->timer[1].control & 0x80 ? &c->alarm : &c->tod;
			*to = (*to & ~(0xffu << shift)) | (uint32_t)v << shift;
			if (to == &c->tod && r != 9) c->tod_stopped = r == 10;
			break;
		}
		case 12: c->serial = (uint8_t)v; break;
		case 13:
			if (v & 0x80) c->mask |= v & 0x1f;
			else c->mask &= (uint8_t)~v;
			cia_irq(n);
			break;
		case 14:
		case 15: {
			timer_cia_t* t = &c->timer[r - 14];
			// The end of the handshake: the keyboard may send the next key
			if (n == 0 && r == 14 && (t->control & 0x40) && !(v & 0x40)) g_key_wait = 4;
			if (v & 0x10) t->count = t->latch;
			t->control = (uint8_t)(v & ~0x10u);
			break;
		}
		default: break;
	}
	if (g_running) am_cpu_cut();  // the next event may be another
}

// ---- Blitter ------------------------------------------------------------------------

static bool g_blit_busy, g_blit_zero;
static int64_t g_blit_end;
static int g_blit_share;  // of its speed that the CPU keeps beside a blitter with priority, in twelfths

static inline uint16_t minterm(unsigned f, unsigned a, unsigned b, unsigned c) {
	unsigned d = 0;
	if (f & 0x80) d |= a & b & c;
	if (f & 0x40) d |= a & b & ~c;
	if (f & 0x20) d |= a & ~b & c;
	if (f & 0x10) d |= a & ~b & ~c;
	if (f & 0x08) d |= ~a & b & c;
	if (f & 0x04) d |= ~a & b & ~c;
	if (f & 0x02) d |= ~a & ~b & c;
	if (f & 0x01) d |= ~a & ~b & ~c;
	return (uint16_t)d;
}

static void blit_line(int height) {
	const unsigned con0 = REG(BLTCON0), con1 = REG(BLTCON1);
	unsigned shift = con0 >> 12, texture = con1 >> 12;
	int32_t error = (int16_t)REG(BLTAPTH + 2);
	bool sign = con1 & 0x40, dotted = false;
	uint32_t c = pointer(BLTCPTH), d = pointer(BLTDPTH);
	const int modulo = (int16_t)REG(BLTCMOD);
	const uint16_t pattern = REG(BLTBDAT);
	while (height--) {
		const uint16_t old = con0 & 0x200 ? chip(c) : REG(BLTCDAT);
		unsigned a = (unsigned)(REG(BLTADAT) & REG(BLTAFWM)) >> shift;
		if ((con1 & 2) && dotted) a = 0;
		dotted = true;
		const unsigned b = pattern >> texture & 1 ? 0xffff : 0;
		texture = (texture - 1) & 15;
		const uint16_t v = minterm(con0 & 0xff, a, b, old);
		if (v) g_blit_zero = false;
		int x = 0, y = 0;
		if (!sign) {
			if (con1 & 0x10) y = con1 & 8 ? -1 : 1;
			else x = con1 & 8 ? -1 : 1;
			error += (int16_t)REG(BLTAMOD);
		} else {
			error += (int16_t)REG(BLTBMOD);
		}
		if (con1 & 0x10) x = con1 & 4 ? -1 : 1;
		else y = con1 & 4 ? -1 : 1;
		sign = (int16_t)error < 0;
		// For lines, C's DMA is what writes too, and D's doesn't matter
		if (con0 & 0x200) am_chip[(d & CHIP_MASK) >> 1] = v;
		if (x > 0 && ++shift == 16) {
			shift = 0;
			c += 2;
		} else if (x < 0 && shift-- == 0) {
			shift = 15;
			c -= 2;
		}
		if (y) {
			c += (uint32_t)(y * modulo);
			dotted = false;
		}
		d = c;
	}
	set_pointer(BLTCPTH, c & CHIP_MASK);
	set_pointer(BLTDPTH, d & CHIP_MASK);
	REG(BLTAPTH + 2) = (uint16_t)error;
	REG(BLTCON0) = (uint16_t)((con0 & 0xfff) | shift << 12);
	REG(BLTCON1) = (uint16_t)((con1 & 0x0fbf) | texture << 12 | (sign ? 0x40 : 0));
}

// Each bit that is set switches between inside and outside, from the right
static inline uint16_t fill(uint16_t v, bool* carry, bool exclusive) {
	unsigned on = v ^ (unsigned)v << 1;  // bit n becomes the parity of bits 0 to n
	on ^= on << 2;
	on ^= on << 4;
	on ^= on << 8;
	if (*carry) on = ~on;
	*carry = on & 0x8000;
	return (uint16_t)(exclusive ? on : on | v);
}

// dma (the channels, as in BLTCON0), f (the minterm) and filled are constants for
// what games do most, so that only that is left of the loop: blit_area()
static inline __attribute__((always_inline)) void blit(int width, int height, unsigned dma, unsigned f, bool filled) {
	const unsigned con0 = REG(BLTCON0), con1 = REG(BLTCON1);
	const uint16_t first_mask = REG(BLTAFWM), last_mask = REG(BLTALWM);
	uint16_t* const ram = am_chip;
	const bool back = con1 & 2;
	const int step = back ? -2 : 2, sign = back ? -1 : 1;
	const unsigned ash = con0 >> 12, bsh = con1 >> 12;
	uint32_t pa = pointer(BLTAPTH), pb = pointer(BLTBPTH), pc = pointer(BLTCPTH), pd = pointer(BLTDPTH);
	const int ma = sign * (int16_t)(REG(BLTAMOD) & 0xfffe), mb = sign * (int16_t)(REG(BLTBMOD) & 0xfffe);
	const int mc = sign * (int16_t)(REG(BLTCMOD) & 0xfffe), md = sign * (int16_t)(REG(BLTDMOD) & 0xfffe);
	uint16_t a = REG(BLTADAT), b = REG(BLTBDAT), c = REG(BLTCDAT);
	uint16_t a_before = 0, b_before = 0, any = 0;
	// Without its DMA, B is what was written, shifted when it was
	uint16_t b_shifted = back ? (uint16_t)(b << bsh) : (uint16_t)(b >> bsh);
	if (bsh) b_shifted |= back ? (uint16_t)(b >> (16 - bsh)) : (uint16_t)(b << (16 - bsh));
	for (int y = 0; y < height; y++) {
		bool carry = con1 & 4;
		for (int x = 0; x < width; x++) {
			if (dma & 0x800) a = ram[(pa & CHIP_MASK) >> 1], pa += (uint32_t)step;
			uint16_t masked = a;
			if (x == 0) masked &= first_mask;
			if (x == width - 1) masked &= last_mask;
			const uint32_t pair = back ? (uint32_t)masked << 16 | a_before : (uint32_t)a_before << 16 | masked;
			const uint16_t as = (uint16_t)(back ? pair >> (16 - ash) : pair >> ash);
			a_before = masked;
			if (dma & 0x400) {
				b = ram[(pb & CHIP_MASK) >> 1], pb += (uint32_t)step;
				const uint32_t two = back ? (uint32_t)b << 16 | b_before : (uint32_t)b_before << 16 | b;
				b_shifted = (uint16_t)(back ? two >> (16 - bsh) : two >> bsh);
				b_before = b;
			}
			if (dma & 0x200) c = ram[(pc & CHIP_MASK) >> 1], pc += (uint32_t)step;
			uint16_t d = minterm(f, as, b_shifted, c);
			if (filled) d = fill(d, &carry, con1 & 0x10);
			any |= d;
			if (dma & 0x100) ram[(pd & CHIP_MASK) >> 1] = d, pd += (uint32_t)step;
		}
		if (dma & 0x800) pa += (uint32_t)ma;
		if (dma & 0x400) pb += (uint32_t)mb;
		if (dma & 0x200) pc += (uint32_t)mc;
		if (dma & 0x100) pd += (uint32_t)md;
	}
	if (any) g_blit_zero = false;
	if (dma & 0x800) set_pointer(BLTAPTH, pa & CHIP_MASK), REG(BLTADAT) = a;
	if (dma & 0x400) set_pointer(BLTBPTH, pb & CHIP_MASK), REG(BLTBDAT) = b;
	if (dma & 0x200) set_pointer(BLTCPTH, pc & CHIP_MASK), REG(BLTCDAT) = c;
	if (dma & 0x100) set_pointer(BLTDPTH, pd & CHIP_MASK);
}

static void blit_area(int width, int height) {
	const unsigned con0 = REG(BLTCON0);
	const bool filled = REG(BLTCON1) & 0x18;
	if (filled) {
		if ((con0 & 0xfff) == 0x9f0) blit(width, height, 0x900, 0xf0, true);
		else blit(width, height, con0 & 0xf00, con0 & 0xff, true);
		return;
	}
	switch (con0 & 0xfff) {
		case 0x100: blit(width, height, 0x100, 0, false); break;      // clear
		case 0x9f0: blit(width, height, 0x900, 0xf0, false); break;  // copy
		case 0xfca: blit(width, height, 0xf00, 0xca, false); break;  // copy through a mask
		case 0x5cc: blit(width, height, 0x500, 0xcc, false); break;
		default: blit(width, height, con0 & 0xf00, con0 & 0xff, false); break;
	}
}

// All of it at once. The time that it takes passes afterwards.
static void start_blit(unsigned size, int cycle) {
	// For each word, by channels. The blitter doesn't use all of them, and the CPU,
	// which wants every second one, gets the others even if the blitter has priority.
	static const uint8_t CLOCKS[16] = {2, 2, 2, 3, 3, 3, 3, 4, 2, 2, 2, 3, 3, 3, 3, 4};
	static const uint8_t SHARE[16] = {12, 12, 12, 8, 12, 8, 8, 6, 12, 0, 0, 0, 8, 0, 0, 0};
	const int height = size >> 6 ? (int)(size >> 6) : 1024, width = size & 63 ? (int)(size & 63) : 64;
	g_blit_zero = true;
	int clocks;
	if (REG(BLTCON1) & 1) {
		blit_line(height);
		clocks = height * 4;
		g_blit_share = 12;
	} else {
		blit_area(width, height);
		clocks = width * height * CLOCKS[REG(BLTCON0) >> 8 & 15];
		g_blit_share = SHARE[REG(BLTCON0) >> 8 & 15];
	}
	g_blit_busy = true;
	g_blit_end = g_base + cycle + clocks * 2;
	if (g_running) am_cpu_cut();
}

// ---- Sound --------------------------------------------------------------------------

typedef struct {
	uint32_t at;
	int left;      // words of the block
	int wait;      // color clocks until the next sample
	uint16_t data;
	int half;      // 0: the word's first sample plays
	bool on;
	int8_t level;
} voice_t;
static voice_t g_voice[4];
static int16_t g_samples[1024];
static int g_sample_count;
static int g_sample_clock;  // color clocks * AM_RATE
static int g_sum, g_sum_clocks;  // of the sample that the line before began

static void voice_word(int n) {
	voice_t* v = &g_voice[n];
	v->data = chip(v->at);
	v->at += 2;
	if (--v->left <= 0) {
		const unsigned r = AUD0 + (unsigned)n * 16;
		v->at = pointer(r);
		v->left = REG(r + 4) ? REG(r + 4) : 65536;
		interrupt((unsigned)INT_AUD0 << n);
	}
}

static void voice_dma(void) {
	for (int n = 0; n < 4; n++) {
		voice_t* v = &g_voice[n];
		const bool on = dma(1u << n);
		if (on == v->on) continue;
		v->on = on;
		if (!on) continue;
		const unsigned r = AUD0 + (unsigned)n * 16;
		v->at = pointer(r);
		v->left = REG(r + 4) ? REG(r + 4) : 65536;
		v->half = 1;
		v->wait = 1;
		interrupt((unsigned)INT_AUD0 << n);
	}
}

static int voice_run(int n, int clocks) {  // returns the sum over the clocks
	voice_t* v = &g_voice[n];
	const unsigned r = AUD0 + (unsigned)n * 16;
	const int volume = REG(r + 8) & 0x40 ? 64 : REG(r + 8) & 0x3f;
	if (!v->on) return v->level * volume * clocks;
	int sum = 0;
	while (clocks >= v->wait) {
		sum += v->level * v->wait;
		clocks -= v->wait;
		v->half ^= 1;
		if (!v->half) voice_word(n);
		v->level = (int8_t)(v->half ? v->data : v->data >> 8);
		v->wait = REG(r + 6) < 113 ? 113 : REG(r + 6);
	}
	v->wait -= clocks;
	return (sum + v->level * clocks) * volume;
}

static void sound_line(void) {
	enum { CLOCK = 3546895 };
	int left = LINE_CC, height[4];  // level and volume, which change with the next sample only
	for (int i = 0; i < 4; i++) {
		const int volume = REG(AUD0 + i * 16 + 8);
		height[i] = g_voice[i].level * (volume & 0x40 ? 64 : volume & 0x3f);
	}
	while (left) {
		int n = (CLOCK - g_sample_clock + AM_RATE - 1) / AM_RATE;
		const bool whole = n <= left;
		if (!whole) n = left;
		for (int i = 0; i < 4; i++) {
			voice_t* v = &g_voice[i];
			if (v->on && n >= v->wait) {
				g_sum += voice_run(i, n);
				const int volume = REG(AUD0 + i * 16 + 8);
				height[i] = v->level * (volume & 0x40 ? 64 : volume & 0x3f);
			} else {
				if (v->on) v->wait -= n;
				g_sum += height[i] * n;
			}
		}
		g_sum_clocks += n;
		left -= n;
		g_sample_clock += n * AM_RATE;
		if (!whole) break;
		g_sample_clock -= CLOCK;
		if (g_sample_count < (int)(sizeof(g_samples) / sizeof(*g_samples))) g_samples[g_sample_count++] = (int16_t)(g_sum / g_sum_clocks);
		g_sum = g_sum_clocks = 0;
	}
}

int am_sound(int16_t* samples, int max) {
	const int n = g_sample_count < max ? g_sample_count : max;
	memcpy(samples, g_samples, (size_t)n * sizeof(*samples));
	g_sample_count = 0;
	return n;
}

// ---- Display ------------------------------------------------------------------------

typedef struct {
	int16_t at;  // color clock
	uint16_t reg, value;
} change_t;
static change_t g_changes[512];
static int g_change_count;

static struct {
	uint16_t con0, con1, con2, start, stop, fetch, fetch_stop, dmacon;
	int16_t modulo[2];
	uint32_t plane[6];
	uint16_t color[32], color565[32];
} g_d;

typedef struct {
	uint32_t at;
	uint16_t pos, ctl, a, b;
	bool on, armed;
} sprite_t;
static sprite_t g_sprite[8];

static uint32_t (*g_spread)[2];       // a byte's 8 bits as 8 pixels
static uint16_t g_lookup[64];         // a pixel's color
static uint8_t g_lookup_from[64];     // with two playfields: the color's number
static bool g_lookup_old;
static uint32_t g_pixel_words[(SPACE * 2 + 64) / 4];  // one byte for each, in the line's resolution
#define g_pixels ((uint8_t*)g_pixel_words)
static uint8_t g_sprite_pixels[SPACE + 32];  // 0, or the color, 16 to 31, and 0x80 in a pair that is behind
static bool g_any_sprite;
static int g_sprites_from, g_sprites_to;  // where
static uint8_t g_sprites_at[SPACE + 32];  // for collisions: a bit for each pair that has a pixel there
static bool g_planes_seen;  // g_pixels isn't empty
static int g_planes_from;  // where the first word is, in low resolution pixels
static bool g_wide, g_wide_seen;
static uint16_t* g_to;
static uint16_t g_held;  // hold and modify

static uint16_t rgb(unsigned c) {
	const unsigned r = c >> 8 & 15, g = c >> 4 & 15, b = c & 15;
	return (uint16_t)((r << 1 | r >> 3) << 11 | (g << 2 | g >> 2) << 5 | (b << 1 | b >> 3));
}

static void build_lookup(void) {
	g_lookup_old = false;
	const bool dual = g_d.con0 & 0x400;
	for (unsigned i = 0; i < 64; i++) {
		if (dual) {
			const unsigned one = (i & 1) | (i >> 1 & 2) | (i >> 2 & 4), two = (i >> 1 & 1) | (i >> 2 & 2) | (i >> 3 & 4);
			const unsigned two_color = two ? two + 8 : 0;
			g_lookup_from[i] = (uint8_t)(g_d.con2 & 0x40 ? (two ? two_color : one) : (one ? one : two_color));
			g_lookup[i] = g_d.color565[g_lookup_from[i]];
		} else {
			g_lookup[i] = i < 32 ? g_d.color565[i] : rgb(g_d.color[i - 32] >> 1 & 0x777);
		}
	}
}

static inline uint16_t hold(unsigned p) {
	switch (p >> 4) {
		case 0: g_held = g_d.color[p]; break;
		case 1: g_held = (uint16_t)((g_held & 0xff0) | (p & 15)); break;
		case 2: g_held = (uint16_t)((g_held & 0x0ff) | (p & 15) << 8); break;
		default: g_held = (uint16_t)((g_held & 0xf0f) | (p & 15) << 4); break;
	}
	return rgb(g_held);
}

// Is the sprite's pair in front of the playfield's pixel?
static inline bool in_front(unsigned pair, unsigned p) {
	if (!p) return true;
	if (!(g_d.con0 & 0x400)) return pair < (g_d.con2 >> 3 & 7u);
	const bool one = p & 0x15, two = p & 0x2a;
	const bool second = g_d.con2 & 0x40 ? two : !one;
	return pair < (second ? g_d.con2 >> 3 & 7u : g_d.con2 & 7u);
}

static uint8_t g_sprite_pair[SPACE + 32];

static int g_pixels_from, g_pixels_to;  // low resolution: beside them, g_pixels is empty

// Pixels go to the picture, in slow memory, in pairs
typedef uint32_t __attribute__((may_alias)) pair_t;

// High resolution, where 16 colors are the most: two pixels at once
static pair_t g_pairs[256];
static bool g_pairs_old;

static void build_pairs(void) {
	for (unsigned i = 0; i < 256; i++) g_pairs[i] = g_lookup[i & 15] | (uint32_t)g_lookup[i >> 4] << 16;
	g_pairs_old = false;
}

// The background only
static void draw_border(int from, int to) {
	if (from >= to) return;
	const uint16_t v = g_lookup[0];
	uint16_t* out = g_to + ((from - FIRST_X) << g_wide);
	int n = (to - from) << g_wide;
	if ((uintptr_t)out & 2) *out++ = v, n--;
	for (; n > 1; n -= 2, out += 2) *(pair_t*)out = v * 0x10001u;
	if (n) *out = v;
	g_held = g_d.color[0];
}

static void draw(int from, int to) {  // low resolution pixels
	if (from < FIRST_X) from = FIRST_X;
	if (to > FIRST_X + AM_WIDTH) to = FIRST_X + AM_WIDTH;
	if (from >= to || !g_to) return;
	if (g_lookup_old) build_lookup(), g_pairs_old = true;
	const int all_from = from, all_to = to;
	if (g_planes_seen) {
		const int a = from > g_pixels_from ? from : g_pixels_from < to ? g_pixels_from : to;
		const int b = to < g_pixels_to ? to : g_pixels_to > a ? g_pixels_to : a;
		draw_border(from, a);
		from = a, to = b;
	}
	const bool fine = g_d.con0 & 0x8000, ham = (g_d.con0 & 0x8c00) == 0x0800;
	const uint16_t* const c = g_lookup;
	if (!g_planes_seen) {
		draw_border(from, to);
	} else if (!g_wide) {
		uint16_t* out = g_to + (from - FIRST_X);
		const uint8_t* p = g_pixels + (fine ? from * 2 : from);
		int n = to - from;
		if (ham) {
			for (int i = 0; i < n; i++) out[i] = hold(p[i]);
		} else if (fine) {
			for (int i = 0; i < n; i++) out[i] = c[p[i * 2]];
		} else {
			if (n > 0 && ((uintptr_t)out & 2)) *out++ = c[*p++], n--;
			for (; n > 1; n -= 2, p += 2, out += 2) *(pair_t*)out = c[p[0]] | (uint32_t)c[p[1]] << 16;
			if (n > 0) *out = c[*p];
		}
	} else {
		pair_t* out = (pair_t*)(g_to + (from - FIRST_X) * 2);
		const uint8_t* p = g_pixels + (fine ? from * 2 : from);
		const int n = to - from;
		if (ham) for (int i = 0; i < n; i++) out[i] = hold(p[i]) * 0x10001u;
		else if (fine && n >= 64) {
			if (g_pairs_old) build_pairs();
			for (int i = 0; i < n; i++) out[i] = g_pairs[p[i * 2] | p[i * 2 + 1] << 4];
		} else if (fine) for (int i = 0; i < n; i++) out[i] = c[p[i * 2]] | (uint32_t)c[p[i * 2 + 1]] << 16;
		else for (int i = 0; i < n; i++) out[i] = c[p[i]] * 0x10001u;
	}
	draw_border(to, all_to);
	from = all_from, to = all_to;
	if (!g_any_sprite) return;
	// Sprites are seen in the window only
	const int first = g_d.start >> 8, last = g_d.stop >> 8 | (~g_d.stop >> 7 & 0x100);
	if (g_line < first || g_line >= last) return;
	const int left = g_d.start & 0xff, right = (g_d.stop & 0xff) | 0x100;
	if (from < left) from = left;
	if (to > right) to = right;
	if (from < g_sprites_from) from = g_sprites_from;
	if (to > g_sprites_to) to = g_sprites_to;
	for (int x = from; x < to; x++) {
		const unsigned s = g_sprite_pixels[x];
		if (!s || !in_front(g_sprite_pair[x], g_pixels[fine ? x * 2 : x])) continue;
		const uint16_t v = g_d.color565[s];
		if (g_wide) g_to[(x - FIRST_X) * 2] = g_to[(x - FIRST_X) * 2 + 1] = v;
		else g_to[x - FIRST_X] = v;
	}
}

static void sprite_lines(void) {  // their DMA
	if (g_line < 25) {  // none in the blank: who is still on must not go through the next picture's list
		for (int i = 0; i < 8; i++) g_sprite[i].on = false;
		return;
	}
	for (int i = 0; i < 8; i++) {
		sprite_t* s = &g_sprite[i];
		const int first = s->pos >> 8 | (s->ctl & 4) << 6, last = s->ctl >> 8 | (s->ctl & 2) << 7;
		const bool on = (g_d.dmacon & (DMA_SPR | DMA_ALL)) == (DMA_SPR | DMA_ALL);
		if (g_line == 25 || g_line == last) {
			s->on = false;
			if (!on) continue;
			s->pos = chip(s->at);
			s->ctl = chip(s->at + 2);
			s->at += 4;
			s->armed = false;
			continue;
		}
		if (g_line == first && g_line > 25) s->on = true;
		if (!s->on || !on) continue;
		s->a = chip(s->at);
		s->b = chip(s->at + 2);
		s->at += 4;
		s->armed = true;
	}
}

// Collisions. Few programs ask for them, so they are only looked for while one does: for some
// seconds after each time. The two registers can't be written, which leaves their places free.
#define COLLISIONS REG(0x00e)  // since the last time it was read
#define COLLISIONS_WANTED REG(0x00c)  // for so many pictures more

static void collide(void) {  // at the end of a line, with what was fetched and placed for it
	const int first = g_d.start >> 8, last = g_d.stop >> 8 | (~g_d.stop >> 7 & 0x100);
	if (g_line < first || g_line >= last) return;
	const int left = g_d.start & 0xff, right = (g_d.stop & 0xff) | 0x100;
	const bool fine = g_d.con0 & 0x8000, dual = g_d.con0 & 0x400;
	// Until the first word of a line arrives, there are no playfields, not even empty ones
	const int planes_from = g_planes_seen ? g_planes_from : SPACE;
	const unsigned planes = REG(CLXCON) >> 6 & 63, value = REG(CLXCON) & planes;
	uint8_t match[64];  // 1: playfield 1, 2: playfield 2
	for (unsigned i = 0; i < 64; i++) {
		match[i] = (uint8_t)(((i ^ value) & planes & 0x15 ? 0 : 1) | ((i ^ value) & planes & 0x2a ? 0 : 2));
	}
	unsigned found = COLLISIONS;
	if (g_any_sprite) {
		const int from = g_sprites_from > left ? g_sprites_from : left, to = g_sprites_to < right ? g_sprites_to : right;
		for (int x = from; x < to; x++) {
			const unsigned pairs = g_sprites_at[x];
			if (!pairs) continue;
			if (pairs & 1) found |= (pairs >> 1 & 7) << 9;
			if (pairs & 2) found |= (pairs >> 2 & 3) << 12;
			if ((pairs & 12) == 12) found |= 1 << 14;
			if (x < planes_from) continue;
			for (int k = 0; k <= fine; k++) {
				unsigned m = match[g_pixels[fine ? x * 2 + k : x] & 63];
				// Without two playfields, the hardware finds the first one only where the second one matches too
				if (m == 1 && !dual) m = 0;
				if (m & 1) found |= pairs << 1;
				if (m & 2) found |= pairs << 5;
			}
		}
	}
	for (int x = (planes_from > left ? planes_from : left) << fine; !(found & 1) && x < right << fine; x++) found |= match[g_pixels[x] & 63] == 3;
	COLLISIONS = (uint16_t)found;
}

static void place_sprites(int from, int to) {  // those that begin there
	for (int i = 7; i >= 0; i--) {
		const sprite_t* s = &g_sprite[i];
		if (!s->armed) continue;
		const int x = (s->pos & 0xff) << 1 | (s->ctl & 1);
		if (x < from || x >= to) continue;
		const bool attached = g_sprite[i | 1].ctl & 0x80;
		const sprite_t* const other = &g_sprite[i ^ 1];
		const bool same = attached && other->armed && other->pos == s->pos && !((other->ctl ^ s->ctl) & 1);
		if (COLLISIONS_WANTED && (!(i & 1) || (REG(CLXCON) >> (12 + (i >> 1)) & 1))) {
			for (int k = 0; k < 16; k++) g_sprites_at[x + k] |= (uint8_t)(((s->a | s->b) >> (15 - k) & 1) << (i >> 1));
		}
		if (same && (i & 1)) continue;  // drawn with the other one
		if (!(s->a | s->b) && !(same && (other->a | other->b))) continue;
		if (!g_any_sprite || x < g_sprites_from) g_sprites_from = x;
		if (!g_any_sprite || x + 16 > g_sprites_to) g_sprites_to = x + 16;
		g_any_sprite = true;
		for (unsigned m = s->a | s->b | (same ? other->a | other->b : 0); m; ) {  // the pixels that it has
			const int k = __builtin_clz(m) - 16;
			m &= ~(0x8000u >> k);
			unsigned v = (s->a >> (15 - k) & 1u) | (s->b >> (15 - k) & 1u) << 1;
			if (same) v |= (other->a >> (15 - k) & 1u) << 2 | (other->b >> (15 - k) & 1u) << 3;
			else if (attached && (i & 1)) v <<= 2;
			g_sprite_pixels[x + k] = (uint8_t)(16 + (attached ? v : v + (unsigned)(i >> 1) * 4));
			g_sprite_pair[x + k] = (uint8_t)(i >> 1);
		}
	}
}

// The odd or the even planes of a line, which scroll together, from pixel x on.
// Pixels go to memory in words of four, so scrolled ones are shifted over two.
static inline __attribute__((always_inline)) void spread_planes(int first, int planes, int x, int words) {
	const uint32_t at[3] = {g_d.plane[first], g_d.plane[first + 2], planes > 2 ? g_d.plane[first + 4] : 0};
	const unsigned shift = (unsigned)(x & 3) * 8;
	uint32_t* out = g_pixel_words + (x >> 2);
	uint32_t carry = 0;
	for (uint32_t w = 0; w < (uint32_t)words * 2; w += 2) {
		const unsigned a = chip(at[0] + w), b = planes > 1 ? chip(at[1] + w) : 0, c = planes > 2 ? chip(at[2] + w) : 0;
		if (!(a | b | c)) {
			if (carry) *out |= carry;
			carry = 0;
			out += 4;
			continue;
		}
		for (int half = 8; half >= 0; half -= 8) {
			const uint32_t* const one = g_spread[a >> half & 0xff];
			const uint32_t* const two = g_spread[b >> half & 0xff];
			const uint32_t* const three = g_spread[c >> half & 0xff];
			for (int k = 0; k < 2; k++) {
				uint32_t f = one[k];
				if (planes > 1) f |= two[k] << 2;
				if (planes > 2) f |= three[k] << 4;
				f <<= first;
				if (shift) {
					*out++ |= f << shift | carry;
					carry = f >> (32 - shift);
				} else {
					*out++ |= f;
				}
			}
		}
	}
	if (carry) *out |= carry;
}

// All planes at once, if they scroll alike
static inline __attribute__((always_inline)) void spread_all(int planes, int x, int words) {
	uint32_t at[6];
	for (int p = 0; p < planes; p++) at[p] = g_d.plane[p];
	const unsigned shift = (unsigned)(x & 3) * 8;
	uint32_t* out = g_pixel_words + (x >> 2);
	uint32_t carry = 0;
	for (uint32_t w = 0; w < (uint32_t)words * 2; w += 2) {
		unsigned v[6], any = 0;
		for (int p = 0; p < planes; p++) any |= v[p] = chip(at[p] + w);
		if (!any) {
			if (carry) *out = carry;
			carry = 0;
			out += 4;
			continue;
		}
		for (int half = 8; half >= 0; half -= 8) {
			uint32_t f[2] = {0, 0};
			for (int p = 0; p < planes; p++) {
				const uint32_t* const from = g_spread[v[p] >> half & 0xff];
				f[0] |= from[0] << p;
				f[1] |= from[1] << p;
			}
			for (int k = 0; k < 2; k++) {
				if (shift) {
					*out++ = f[k] << shift | carry;
					carry = f[k] >> (32 - shift);
				} else {
					*out++ = f[k];
				}
			}
		}
	}
	if (carry) *out = carry;
}

// The modulo is added with the last word of a line, with the value that it has then: Menace sets it
// for its status bar while the bar's first line is being fetched
static int g_modulo_planes, g_modulo_at;  // how many planes still get it, and when

static void add_modulo(void) {
	for (int p = 0; p < g_modulo_planes; p++) g_d.plane[p] += (uint32_t)g_d.modulo[p & 1];
	g_modulo_planes = 0;
}

static void fetch_planes(void) {
	const int first = g_d.start >> 8, last = g_d.stop >> 8 | (~g_d.stop >> 7 & 0x100);
	if (g_line < first || g_line >= last || (g_d.dmacon & (DMA_BPL | DMA_ALL)) != (DMA_BPL | DMA_ALL)) return;
	const bool fine = g_d.con0 & 0x8000;
	int planes = g_d.con0 >> 12 & 7;
	if (planes > (fine ? 4 : 6)) planes = fine ? 4 : 6;
	int begin = g_d.fetch & 0xfc, end = g_d.fetch_stop & 0xfc;
	if (begin < 0x18) begin = 0x18;
	if (end > 0xd8) end = 0xd8;
	if (!planes || end < begin) return;
	const int words = fine ? ((end - begin + 7) / 8 + 1) * 2 : (end - begin + 7) / 8 + 1;
	const int base = fine ? (begin * 2 + 9) * 2 : begin * 2 + 17;
	const int limit = fine ? SPACE * 2 : SPACE;
	int count = words;  // what there is room for
	const bool alike = planes > 1 && !((g_d.con1 ^ g_d.con1 >> 4) & (fine ? 7 : 15));
	if (alike && (g_to || COLLISIONS_WANTED)) {
		const int scroll = g_d.con1 & 15, x = base + (fine ? (scroll & 7) * 2 : scroll);
		while (count > 0 && x + (count - 1) * 16 + 20 >= limit) count--;
		switch (planes) {
			case 2: spread_all(2, x, count); break;
			case 3: spread_all(3, x, count); break;
			case 4: spread_all(4, x, count); break;
			case 5: spread_all(5, x, count); break;
			default: spread_all(6, x, count); break;
		}
	}
	for (int p = alike ? 2 : 0; p < 2; p++) {
		const int scroll = (p ? g_d.con1 >> 4 : g_d.con1) & 15, n = (planes + 1 - p) / 2;
		const int x = base + (fine ? (scroll & 7) * 2 : scroll);
		while (count > 0 && x + (count - 1) * 16 + 20 >= limit) count--;
		switch (g_to || COLLISIONS_WANTED ? n : 0) {
			case 1: spread_planes(p, 1, x, count); break;
			case 2: spread_planes(p, 2, x, count); break;
			case 3: spread_planes(p, 3, x, count); break;
			default: break;
		}
		count = words;
	}
	for (int p = 0; p < planes; p++) g_d.plane[p] += (uint32_t)(words * 2);
	g_modulo_planes = planes;
	g_modulo_at = begin + (fine ? words / 2 - 1 : words - 1) * 8 + 4;
	if (!g_to && !COLLISIONS_WANTED) return;
	g_planes_seen = true;
	g_planes_from = base >> fine;
	// Only the window is seen
	const int left = (g_d.start & 0xff) << fine, right = ((g_d.stop & 0xff) | 0x100) << fine;
	g_pixels_from = left >> fine;
	g_pixels_to = (right + fine) >> fine;
	memset(g_pixels, 0, (size_t)left);
	if (right < limit) memset(g_pixels + right, 0, (size_t)(limit - right));
}

static void apply(const change_t* c) {
	const unsigned r = c->reg, v = c->value;
	if (r >= COLOR00 && r < COLOR00 + 64) {
		const unsigned n = (r - COLOR00) >> 1;
		g_d.color[n] = v & 0xfff;
		g_d.color565[n] = rgb(v);
		g_pairs_old = true;
		if (g_lookup_old) return;
		if (g_d.con0 & 0x400) {
			for (unsigned i = 0; n < 16 && i < 64; i++)
				if (g_lookup_from[i] == n) g_lookup[i] = g_d.color565[n];
			return;
		}
		g_lookup[n] = g_d.color565[n];
		g_lookup[n + 32] = rgb(v >> 1 & 0x777);
	} else if (r >= BPL1PTH && r < BPL1PTH + 24) {
		uint32_t* p = &g_d.plane[(r - BPL1PTH) >> 2];
		*p = r & 2 ? (*p & 0xffff0000u) | (v & 0xfffe) : (*p & 0xffff) | v << 16;
	} else if (r >= SPR0PTH && r < SPR0PTH + 32) {
		uint32_t* p = &g_sprite[(r - SPR0PTH) >> 2].at;
		*p = r & 2 ? (*p & 0xffff0000u) | (v & 0xfffe) : (*p & 0xffff) | v << 16;
	} else if (r >= SPR0POS && r < SPR0POS + 64) {
		sprite_t* s = &g_sprite[(r - SPR0POS) >> 3];
		switch (r & 6) {
			case 0: s->pos = (uint16_t)v; break;
			case 2:
				s->ctl = (uint16_t)v;
				s->armed = false;
				break;
			case 4:
				s->a = (uint16_t)v;
				s->armed = true;
				break;
			default: s->b = (uint16_t)v; break;
		}
	} else {
		switch (r) {
			case BPLCON0: g_d.con0 = (uint16_t)v; g_lookup_old = true; break;
			case BPLCON1: g_d.con1 = (uint16_t)v; break;
			case BPLCON2: g_d.con2 = (uint16_t)v; g_lookup_old = true; break;
			case DIWSTRT: g_d.start = (uint16_t)v; break;
			case DIWSTOP: g_d.stop = (uint16_t)v; break;
			case DDFSTRT: g_d.fetch = (uint16_t)v; break;
			case DDFSTOP: g_d.fetch_stop = (uint16_t)v; break;
			case BPL1MOD:
			case BPL2MOD: g_d.modulo[(r - BPL1MOD) >> 1] = (int16_t)(v & 0xfffe); break;
			case DMACON: g_d.dmacon = (uint16_t)v; break;
			default: break;
		}
	}
}

static void note(unsigned r, unsigned v, int at) {
	if (g_change_count == (int)(sizeof(g_changes) / sizeof(*g_changes))) return;
	int i = g_change_count++;
	for (; i > 0 && g_changes[i - 1].at > at; i--) g_changes[i] = g_changes[i - 1];
	g_changes[i] = (change_t){(int16_t)at, (uint16_t)r, (uint16_t)v};
}

static void draw_line(uint16_t* to) {
	enum { SPRITES_AT = 0x18 };
	g_to = to;  // NULL: only what the next line needs
	// Collisions are the same whether the picture is shown or not
	const bool look = COLLISIONS_WANTED, fill = to || look;
	if (fill) {
		if (g_planes_seen) memset(g_pixel_words, 0, sizeof(g_pixel_words));
		if (g_any_sprite) {
			memset(g_sprite_pixels, 0, sizeof(g_sprite_pixels));
			memset(g_sprites_at, 0, sizeof(g_sprites_at));
		}
		g_planes_seen = g_any_sprite = false;
	}
	g_held = g_d.color[0];
	bool sprites = false, planes = false;
	int drawn = 0;
	for (int i = 0; i <= g_change_count; i++) {
		const change_t* c = i < g_change_count ? &g_changes[i] : NULL;
		const int at = c ? c->at : LINE_CC;
		if (!sprites && at >= SPRITES_AT) {
			sprite_lines();
			sprites = true;
		}
		if (!planes && at >= (g_d.fetch & 0xfc) + 4) {
			fetch_planes();
			planes = true;
			if (g_d.con0 & 0x8000) g_wide_seen = true;
		}
		// What only the next line's DMA looks at needn't divide the line
		const bool same = c && c->reg >= COLOR00 && g_d.color[(c->reg - COLOR00) >> 1 & 31] == (c->value & 0xfff);
		const bool seen = !c || (c->reg >= SPR0POS && !same) || c->reg == BPLCON0 || c->reg == BPLCON2;
		if (seen && sprites && fill) {
			// Shadow of the Beast changes the sky's color at both edges of its window
			const int x = c ? at * 2 + 4 : SPACE;
			if (x > drawn) {
				place_sprites(drawn, x);
				draw(drawn, x);
				drawn = x;
			}
		}
		if (g_modulo_planes && at >= g_modulo_at) add_modulo();
		if (c && !same) apply(c);
	}
	add_modulo();
	if (look) collide();
	g_change_count = 0;
}

// ---- Registers ----------------------------------------------------------------------

static uint32_t g_cop;
static int g_cop_at;      // color clock of its next instruction in this line
static bool g_cop_on, g_cop_waits;
static uint16_t g_cop_1, g_cop_2;

// Kickstart 1.3's lists point COP1LC to another list for a part of the picture, and back
// further down. WHDLoad turns the copper off at the start of a picture, to load a file,
// but with a 68000 it can be late, when a task of the game comes first. It can't read
// COP1LC, so that stayed where it was, and the picture was noise from then on. So it gets
// back what it had at the start of the picture. Only with fast RAM, which WHDLoad needs:
// the real chip doesn't do this.
static uint16_t g_cop_first[2];
static bool g_cop_moved;  // by the copper, in this picture

static void copper_off(void) {
	const bool ended = !g_cop_on || (g_cop_waits && g_cop_1 == 0xffff);
	if (!am_fast || !g_cop_moved || ended) return;
	REG(COP1LCH) = g_cop_first[0];
	REG(COP1LCH + 2) = g_cop_first[1];
	g_cop_moved = false;
}

static void jump(unsigned list, int at) {
	g_cop = pointer(list);
	g_cop_on = true;
	g_cop_waits = false;
	g_cop_at = at + 4;
	if (g_running) am_cpu_cut();
}

static void reg_write(unsigned r, unsigned v, int at) {
	if (r < 0x020) return;  // these can only be read
	switch (r) {
		case CLXCON: COLLISIONS_WANTED = 250; break;
		case DSKLEN: start_disk(v); break;
		case 0x036:  // JOYTEST sets the mouse's counters
			g_mouse_y = (uint8_t)((g_mouse_y & 3) | (v >> 8 & 0xfc));
			g_mouse_x = (uint8_t)((g_mouse_x & 3) | (v & 0xfc));
			break;
		case COP1LCH:
		case COP1LCH + 2: g_cop_moved = !g_running; break;
		case COPJMP1: jump(COP1LCH, at); return;
		case COPJMP2: jump(COP2LCH, at); return;
		case BLTSIZE:
			REG(r) = (uint16_t)v;
			start_blit(v, at * 2);
			return;
		case DMACON: {
			const bool copper_was_off = !dma(DMA_COP);
			set_clear(&g_dmacon, v & 0x87ff);
			if (g_running && !copper_was_off && !dma(DMA_COP)) copper_off();
			if (copper_was_off && g_cop_at < at) g_cop_at = at;
			voice_dma();
			note(DMACON, g_dmacon, at);
			if (g_running) am_cpu_cut();
			return;
		}
		case INTENA:
			set_clear(&g_intena, v);
			update_irq();
			return;
		case INTREQ:
			set_clear(&g_intreq, v);
			// The CIAs hold their line as long as their own flag is set
			for (int n = 0; n < 2; n++) {
				if (g_cia[n].flags & 0x80) g_intreq |= n ? INT_EXTER : INT_PORTS;
			}
			update_irq();
			return;
		case ADKCON: set_clear(&g_adkcon, v); return;
		default: break;
	}
	REG(r) = (uint16_t)v;
	if ((r >= DIWSTRT && r <= DDFSTOP) || (r >= BPL1PTH && r < 0x1c0)) note(r, v, at);
	else if (r >= AUD0 && r < AUD0 + 64 && (r & 15) == 10) {  // a sample without DMA
		const int n = (int)(r - AUD0) >> 4;
		if (!g_voice[n].on) {
			g_voice[n].level = (int8_t)(v >> 8);
			interrupt((unsigned)INT_AUD0 << n);
		}
	}
}

static unsigned reg_read(unsigned r) {
	const int cycle = now();
	// The beam is read at the end of the instruction. That can be in the next line:
	// who waits for line 0 sees it there, before the interrupt of the picture comes.
	// INTREQR too: who waits there for the next picture, with the interrupt on that
	// clears it, only gets to see it this way.
	const bool late = r - 4u < 4 || r == 0x01e;
	int line = g_line, clock = (late && g_running ? g_cycle + am_cpu_access() : cycle) / 2;
	if (clock >= LINE_CC) clock -= LINE_CC, line = line + 1 < g_lines ? line + 1 : 0;
	switch (r) {
		case 0x002: {
			const bool busy = g_blit_busy && g_base + cycle < g_blit_end;
			return g_dmacon | (busy ? 0x4000u : 0) | (g_blit_zero ? 0x2000u : 0);
		}
		case 0x004: return (g_long ? 0x8000u : 0) | (unsigned)line >> 8;
		case 0x006: return (unsigned)(line & 0xff) << 8 | (unsigned)clock;
		case 0x00a: g_input_read = true; return (unsigned)g_mouse_y << 8 | g_mouse_x;
		case 0x00c: g_input_read = true; return joystick_counters();
		case 0x00e: {
			const unsigned found = COLLISIONS;
			COLLISIONS = 0;
			COLLISIONS_WANTED = 250;
			return 0x8000 | found;
		}
		case 0x010: return g_adkcon;
		case 0x016: g_input_read = true; return 0xfbffu | (g_right ? 0 : 0x400u);
		case 0x018: return 0x3000;  // nothing waits at the serial port
		case 0x01a: return disk_byte();
		case 0x01c: return g_intena;
		case 0x01e: return g_intreq | (line < g_line ? INT_VERTB : 0);
		default: return 0xffff;
	}
}

// The board with the fast RAM is the first that Kickstart finds. The hard disk's comes
// after it, when this one has its place.
static unsigned g_fast_low;     // the first half of its address
static bool g_fast_unwanted;    // Kickstart has no place for it

static bool fast_waits(void) {
	return am_fast && !am_fast_size && !g_fast_unwanted;
}

static unsigned fast_board_read(unsigned a, bool word) {
	static const uint8_t ID[16] = {0xe7, 2, 0, 0, 0x07, 0xdb};  // 4 MB, to be added to the free memory
	const unsigned v = a < 0xe80080 ? am_board_identity(ID, a & 0x7e) : 0xffff;
	return word ? v : a & 1 ? v & 0xff : v >> 8;
}

static bool fast_fits(uint32_t base) {
	return base >= 0x200000 && base <= 0xa00000 - AM_FAST_BYTES && !(base & 0xffff);
}

static void fast_board_write(unsigned a, bool word, unsigned v) {
	const unsigned four = (word ? v >> 12 : v >> 4) & 15;
	if (a == 0xe8004a) g_fast_low = four;
	if (a == 0xe8004c) g_fast_unwanted = true;
	if (a != 0xe80048) return;
	const uint32_t base = four << 20 | g_fast_low << 16;
	if (!fast_fits(base)) {
		g_fast_unwanted = true;
		return;
	}
	am_fast_base = base;
	am_fast_size = AM_FAST_BYTES;
}

unsigned am_io_read(unsigned a, bool word) {
	if (a < 0x200000) {
		if (g_overlay && a < 0x80000) return word ? am_rom[(a & 0x7ffff) >> 1] : ((const uint8_t*)am_rom)[(a & 0x7ffff) ^ 1];
		a &= CHIP_MASK;
		return word ? am_chip[a >> 1] : ((const uint8_t*)am_chip)[a ^ 1];
	}
	if (a >= 0xa00000 && a < 0xc00000) {
		const unsigned r = a >> 8 & 15;
		const unsigned low = a & 0x1000 ? 0xff : 0, high = a & 0x2000 ? 0xff : 0;
		if (word) return (high ? 0xff : cia_read(1, r)) << 8 | (low ? 0xff : cia_read(0, r));
		if (a & 1) return low ? 0xff : cia_read(0, r);
		return high ? 0xff : cia_read(1, r);
	}
	if (a >= 0xdff000 && a < 0xe00000) {
		const unsigned v = reg_read(a & 0x1fe);
		return word ? v : a & 1 ? v & 0xff : v >> 8;
	}
	if (a >= 0xe80000 && a < 0xf00000) return fast_waits() ? fast_board_read(a, word) : am_hard_read(a, word);
	return word ? 0xffff : 0xff;
}

void am_io_write(unsigned a, bool word, unsigned v) {
	if (a < 0x200000) {
		a &= CHIP_MASK;
		if (word) am_chip[a >> 1] = (uint16_t)v;
		else ((uint8_t*)am_chip)[a ^ 1] = (uint8_t)v;
	} else if (a >= 0xa00000 && a < 0xc00000) {
		const unsigned r = a >> 8 & 15;
		if (!(a & 0x1000) && (word || (a & 1))) cia_write(0, r, v & 0xff);
		if (!(a & 0x2000) && (word || !(a & 1))) cia_write(1, r, word ? v >> 8 : v);
	} else if (a >= 0xdff000 && a < 0xe00000) {
		reg_write(a & 0x1fe, word ? v : v << 8 | v, now() / 2);
	} else if (a >= 0xe80000 && a < 0xf00000) {
		if (fast_waits()) fast_board_write(a, word, v);
		else am_hard_write(a, word, v);
	}
}

// ---- Copper -------------------------------------------------------------------------

// The color clock in this line from which the copper's comparison is true, or LINE_CC
static int wait_over(unsigned one, unsigned two, int from) {
	const unsigned vm = (two >> 8 & 0x7f) | 0x80, hm = two & 0xfe;
	const unsigned v = (unsigned)g_line & 0xff & vm, want = one >> 8 & vm;
	if (v > want) return from;
	if (v < want) return LINE_CC;
	for (int h = (from + 1) & ~1; h < 0xe2; h += 2) {
		if (((unsigned)h & hm) >= (one & hm)) return h;
	}
	return LINE_CC;
}

static void copper(void) {
	while (g_cop_on && g_cop_at < LINE_CC) {
		if (g_cop_waits) {
			if (!(g_cop_2 & 0x8000) && g_blit_busy) {
				const int64_t end = (g_blit_end - g_base + 1) / 2;
				if (end > g_cop_at) {
					g_cop_at = end < LINE_CC ? (int)end : LINE_CC;
					if (g_cop_at * 2 > g_cycle) return;
					continue;
				}
			}
			const int at = wait_over(g_cop_1, g_cop_2, g_cop_at);
			g_cop_at = at;
			if (at >= LINE_CC) return;
			g_cop_waits = false;
			g_cop_at += 2;
			if (at * 2 > g_cycle) return;  // the CPU comes first
		}
		const uint16_t one = chip(g_cop), two = chip(g_cop + 2);
		g_cop += 4;
		g_cop_at += 4;
		if (!(one & 1)) {
			const unsigned r = one & 0x1fe;
			if (r < (REG(COPCON) & 2 ? 0x40 : 0x80)) {
				g_cop_on = false;
				return;
			}
			reg_write(r, two, g_cop_at);
		} else if (two & 1) {  // skip
			if (wait_over(one, two, g_cop_at) == g_cop_at) g_cop += 4;
		} else {
			g_cop_1 = one;
			g_cop_2 = two;
			g_cop_waits = true;
		}
	}
}

// ---- The machine --------------------------------------------------------------------

static void run_line(void) {
	while (g_cycle < LINE_CYCLES) {
		int to = LINE_CYCLES;
		const bool cop = g_cop_on && dma(DMA_COP);
		if (cop && g_cop_at * 2 < to) to = g_cop_at * 2;
		if (g_blit_busy && g_blit_end - g_base < to) to = (int)(g_blit_end - g_base);
		const int timer = g_cycle + cia_next();
		if (timer < to) to = timer;
		if (to > g_cycle) {
			const int share = g_blit_busy && dma(DMA_NASTY) ? g_blit_share : 12;
			const int cycles = (to - g_cycle) * share / 12;
			if (!cycles) {
				g_cycle = to;  // the blitter leaves the CPU no memory
			} else {
				g_running = true;
				const int took = am_cpu_run(cycles);
				g_running = false;
				g_cycle += took > 0 ? took * 12 / share : to - g_cycle;
			}
		}
		if (g_blit_busy && g_base + g_cycle >= g_blit_end) {
			g_blit_busy = false;
			interrupt(INT_BLIT);
		}
		cia_sync(0);
		cia_sync(1);
		if (cop && g_cop_on && g_cop_at * 2 <= g_cycle) copper();
	}
	g_cycle -= LINE_CYCLES;
	g_base += LINE_CYCLES;
	if (g_cop_on) g_cop_at = g_cop_at > LINE_CC ? g_cop_at - LINE_CC : 0;
}

static void keyboard_line(void) {
	if (g_key_wait > 0) {
		g_key_wait--;
		return;
	}
	if (g_key_in == g_key_out || (g_cia[0].timer[0].control & 0x40)) return;
	g_cia[0].serial = (uint8_t)~g_keys[g_key_out++ % sizeof(g_keys)];
	g_key_wait = 2000;  // if nobody answers
	cia_flag(0, 8);
}

bool am_disk_reading(void) {
	return g_disk_read;
}

bool am_input_read(void) {
	return g_input_read;
}

bool am_disk_motor(void) {
	return g_drive[0].motor || g_drive[1].motor;
}

int am_frame(uint16_t* pixels) {
	g_disk_read = g_input_read = false;
	if (REG(BPLCON0) & 4) g_long = !g_long;
	else g_long = true;
	g_lines = g_long ? 313 : 312;
	g_wide = g_wide_seen;
	g_wide_seen = false;
	const int width = g_wide ? AM_WIDTH * 2 : AM_WIDTH;
	for (g_line = 0; g_line < g_lines; g_line++) {
		if (g_line == 0) {
			interrupt(INT_VERTB);
			cia_tod(0);
			g_cop_first[0] = REG(COP1LCH);
			g_cop_first[1] = REG(COP1LCH + 2);
			g_cop_moved = false;
			jump(COP1LCH, 0);  // also while its DMA is off
		}
		run_line();
		const int y = g_line - FIRST_LINE;
		draw_line(pixels && y >= 0 && y < AM_LINES ? pixels + y * width : NULL);
		sound_line();
		disk_line();
		keyboard_line();
		cia_tod(1);
	}
	g_line = 0;
	if (COLLISIONS_WANTED) COLLISIONS_WANTED--;
	// The disk's index, 5 times a second
	if ((turns(0) || turns(1)) && ++g_turn >= 10) {
		g_turn = 0;
		cia_flag(1, 16);
	}
	return width;
}

void am_reset_devices(void) {
	memset(g_reg, 0, sizeof(g_reg));
	REG(DSKSYNC) = 0x4489;
	const int64_t ticks = g_cia[0].ticks;
	memset(g_cia, 0, sizeof(g_cia));
	for (int n = 0; n < 2; n++) {
		g_cia[n].ticks = ticks;
		g_cia[n].timer[0].latch = g_cia[n].timer[1].latch = 0xffff;
		g_cia[n].timer[0].count = g_cia[n].timer[1].count = 0xffff;
	}
	memset(g_voice, 0, sizeof(g_voice));
	memset(g_sprite, 0, sizeof(g_sprite));
	memset(&g_d, 0, sizeof(g_d));
	g_lookup_old = true;
	g_dmacon = g_intena = g_intreq = g_adkcon = 0;
	g_change_count = 0;
	g_cop_on = false;
	g_blit_busy = false;
	keep_track();
	for (int d = 0; d < 2; d++) g_drive[d].motor = g_drive[d].selected = false;
	g_disk_left = 0;
	g_disk_armed = false;
	am_hard_reset();
	am_fast_size = 0;  // what is in it stays, as in the other memory
	g_fast_low = 0;
	g_fast_unwanted = false;
	set_overlay(true);
	am_cpu_irq(0);
}

void am_reset(void) {
	am_reset_devices();
	am_cpu_reset();
}

void am_free(void) {
	am_cpu_free();
	free(am_chip);
	free(am_slow);
	free(am_rom);
	free(g_track);
	free(g_spread);
	am_chip = am_slow = am_rom = g_track = NULL;
	g_spread = NULL;
	memset(g_drive, 0, sizeof(g_drive));
	g_second = false;
	am_fast_ram(false);
}

bool am_fast_ram(bool there) {
	if (there == (am_fast != NULL)) return true;
	am_fast_size = 0;
	free(am_fast);
	am_fast = there ? calloc(1, AM_FAST_BYTES) : NULL;
	return !there || am_fast;
}

bool am_init(void) {
	am_chip = calloc(1, CHIP_BYTES);
	am_slow = calloc(1, SLOW_BYTES);
	am_rom = calloc(1, ROM_BYTES);
	g_track = malloc(TRACK_WORDS * sizeof(*g_track));
	g_spread = malloc(256 * sizeof(*g_spread));
	if (!am_chip || !am_slow || !am_rom || !g_track || !g_spread || !am_cpu_init()) return am_free(), false;
	am_slow_size = SLOW_BYTES;
	for (unsigned b = 0; b < 256; b++) {
		g_spread[b][0] = g_spread[b][1] = 0;
		for (unsigned k = 0; k < 8; k++) g_spread[b][k >> 2] |= (b >> (7 - k) & 1u) << (k & 3) * 8;
	}
	return true;
}

// The smaller ROM is there twice, as on the Amiga
bool am_kickstart(const uint8_t* data, size_t size) {
	if (size != ROM_BYTES && size != ROM_BYTES / 2) return false;
	for (size_t i = 0; i < ROM_BYTES / 2; i++) {
		const uint8_t* const p = data + i * 2 % size;
		am_rom[i] = (uint16_t)(p[0] << 8 | p[1]);
	}
	return true;
}

void am_switch_on(void) {
	memset(am_chip, 0, CHIP_BYTES);
	memset(am_slow, 0, SLOW_BYTES);
	if (am_fast) memset(am_fast, 0, AM_FAST_BYTES);
	// As if it had just been switched on, so that a game runs the same each time
	g_base = g_blit_end = 0;
	g_cycle = g_line = g_lines = g_cop_at = 0;
	g_long = g_running = g_blit_zero = false;
	g_joy = g_mouse_x = g_mouse_y = 0;
	g_left = g_right = false;
	g_key_in = g_key_out = 0;
	g_key_wait = 0;
	keep_track();
	g_drive[0].cylinder = g_drive[1].cylinder = 0;
	g_drive[0].changed = g_drive[1].changed = true;
	g_side = g_disk_place = g_disk_seen = g_turn = 0;
	g_disk_word = 0;
	g_disk_wait_sync = g_disk_writing = g_track_written = false;
	g_track_number = -1;
	memset(g_cia, 0, sizeof(g_cia));
	g_sample_count = g_sample_clock = g_sum = g_sum_clocks = 0;
	g_cop = g_cop_1 = g_cop_2 = 0;
	g_cop_waits = g_wide = g_wide_seen = g_any_sprite = false;
	g_held = 0;
	memset(g_pixel_words, 0, sizeof(g_pixel_words));
	g_planes_seen = false;
	memset(g_sprite_pixels, 0, sizeof(g_sprite_pixels));
	memset(g_sprite_pair, 0, sizeof(g_sprite_pair));
	am_reset();
}

// ---- States -------------------------------------------------------------------------

// Everything that a picture leaves for the next one, but for what follows from it
static const struct {
	void* at;
	size_t size;
} PARTS[] = {
#define PART(v) {&v, sizeof(v)}
	PART(g_reg), PART(g_dmacon), PART(g_intena), PART(g_intreq), PART(g_adkcon), PART(g_base), PART(g_cycle), PART(g_lines),
	PART(g_mouse_x), PART(g_mouse_y), PART(g_keys), PART(g_key_in), PART(g_key_out), PART(g_key_wait),
	PART(g_drive[0].cylinder), PART(g_side), PART(g_disk_place), PART(g_turn), PART(g_disk_left), PART(g_disk_word), PART(g_disk_seen),
	PART(g_cia), PART(g_blit_end), PART(g_blit_share), PART(g_voice), PART(g_sample_clock), PART(g_sum), PART(g_sum_clocks),
	PART(g_d), PART(g_sprite), PART(g_cop), PART(g_cop_at), PART(g_cop_1), PART(g_cop_2),
#undef PART
};
static bool* const FLAGS[] = {
	&g_long, &g_overlay, &g_drive[0].motor, &g_drive[0].selected, &g_drive[0].changed, &g_disk_wait_sync, &g_disk_armed,
	&g_blit_busy, &g_blit_zero, &g_wide_seen, &g_cop_on, &g_cop_waits,
};

// A damaged file must not lead out of an array or into an endless loop
static bool state_is_usable(void) {
	for (int n = 0; n < 4; n++)
		if (g_voice[n].wait < 0 || g_voice[n].wait > 0xffff) return false;
	return g_cycle >= 0 && g_cycle < LINE_CYCLES * 4 && (g_lines == 312 || g_lines == 313) &&
	       g_drive[0].cylinder >= 0 && g_drive[0].cylinder <= 82 && (g_side | 1) == 1 && g_disk_place >= 0 && g_disk_place < TRACK_WORDS &&
	       g_disk_left >= 0 && g_disk_left < 0x4000 && g_blit_share >= 0 && g_blit_share <= 12 &&
	       g_blit_end - g_base < 1 << 24 && g_sample_clock >= 0 && g_sample_clock < 3546895 && g_sum_clocks >= 0 &&
	       g_sum_clocks < LINE_CC && g_cop_at >= 0 && g_cop_at < LINE_CC * 4;
}

bool am_state(am_io_t io, void* ctx, bool load) {
	uint8_t flags[sizeof(FLAGS) / sizeof(*FLAGS)];
	for (size_t i = 0; i < sizeof(flags); i++) flags[i] = *FLAGS[i];
	bool ok = io(ctx, flags, sizeof(flags));
	for (size_t i = 0; ok && i < sizeof(PARTS) / sizeof(*PARTS); i++) ok = io(ctx, PARTS[i].at, PARTS[i].size);
	ok = ok && am_cpu_state(io, ctx, load) && io(ctx, am_chip, CHIP_BYTES) && io(ctx, am_slow, SLOW_BYTES);
	if (!ok || !load) return ok;
	for (size_t i = 0; i < sizeof(flags); i++) *FLAGS[i] = flags[i] & 1;
	if (!state_is_usable()) return false;
	set_overlay(g_overlay);
	g_line = g_change_count = g_sample_count = 0;
	g_track_number = -1;
	g_track_drive = 0;
	g_disk_writing = g_track_written = false;
	g_lookup_old = g_planes_seen = g_any_sprite = true;  // the last ones must go
	return true;
}

bool am_state_writing(am_io_t io, void* ctx, bool load) {
	int32_t v[3] = {g_disk_writing, g_track_written, g_track_number};
	if (!io(ctx, v, sizeof(v))) return false;
	if (v[1] && !io(ctx, g_track, TRACK_WORDS * sizeof(*g_track))) return false;
	if (!load) return true;
	if (v[2] < -1 || v[2] > 165) return false;
	g_disk_writing = v[0];
	g_track_written = v[1];
	g_track_number = v[1] ? v[2] : -1;
	return true;
}

bool am_state_second(am_io_t io, void* ctx, bool load) {
	int32_t v[6] = {g_second, g_drive[1].cylinder, g_drive[1].motor, g_drive[1].selected, g_drive[1].changed, g_track_drive};
	if (!io(ctx, v, sizeof(v))) return false;
	if (!load) return true;
	if (v[1] < 0 || v[1] > 82 || (v[5] | 1) != 1 || (v[0] != 0) != g_second) return false;
	g_drive[1].cylinder = v[1];
	g_drive[1].motor = v[2];
	g_drive[1].selected = v[3];
	g_drive[1].changed = v[4];
	g_track_drive = v[5];
	return true;
}

bool am_state_fast(am_io_t io, void* ctx, bool load) {
	am_fast_t head = {am_fast != NULL, am_fast_size ? am_fast_base : 0, {0}};
	const size_t words = AM_FAST_PAGE / 2, pages = sizeof(head.pages) * 8;
	if (!load && am_fast)
		for (size_t n = 0; n < pages; n++) {
			const uint32_t* const p = (const uint32_t*)(am_fast + n * words);
			uint32_t any = 0;
			for (size_t i = 0; i < AM_FAST_PAGE / 4 && !any; i++) any = p[i];
			if (any) head.pages[n / 8] |= 1 << n % 8;
		}
	if (!io(ctx, &head, sizeof(head))) return false;
	if (load) {
		if ((head.on != 0) != (am_fast != NULL) || (head.base && (!am_fast || !fast_fits(head.base)))) return false;
		am_fast_base = head.base;
		am_fast_size = head.base ? AM_FAST_BYTES : 0;
		if (am_fast) memset(am_fast, 0, AM_FAST_BYTES);
	}
	for (size_t n = 0; am_fast && n < pages; n++)
		if ((head.pages[n / 8] >> n % 8 & 1) && !io(ctx, am_fast + n * words, AM_FAST_PAGE)) return false;
	return true;
}
