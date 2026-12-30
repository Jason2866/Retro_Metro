// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The STE's own hardware: see st_ste.h

#include "machines/st/st_ste.h"

#include <math.h>
#include <string.h>

#define NEVER INT64_MAX
#define SHARED_ACCESSES 64  // that blitter and CPU get in turn
#define SHARED_CYCLES (SHARED_ACCESSES * 4)

st_ste_t g_ste;
int64_t g_ste_next = NEVER;

static void find_next(void) {
	g_ste_next = NEVER;
	if (!g_ste.on) return;
	if (g_ste.playing) g_ste_next = g_ste.end_at;
	if (g_ste.blit_next < g_ste_next) g_ste_next = g_ste.blit_next;
}

// ---- Sound from memory --------------------------------------------------------------

static int16_t g_out[2048];
static uint32_t g_out_n, g_out_frac, g_per_sample;
static int64_t g_out_at;
static int32_t g_left, g_right, g_ym;  // how loud, 256 is as it is

static void find_volumes(void) {
	// Steps of 2 dB, down from 40 for both and from 20 for one side
	const int master = g_ste.master < 40 ? 40 - g_ste.master : 0;
	const int left = master + (g_ste.left < 20 ? 20 - g_ste.left : 0);
	const int right = master + (g_ste.right < 20 ? 20 - g_ste.right : 0);
	const float l = powf(10, -0.1f * (float)left), r = powf(10, -0.1f * (float)right);
	// A sample goes to 128 and both sides to one speaker: as loud as one voice of the YM2149
	g_left = (int32_t)(40 * 256 * l);
	g_right = (int32_t)(40 * 256 * r);
	g_ym = g_ste.mixing == 1 ? (int32_t)(256 * (l + r) / 2 + 0.5f) : 0;
}

static int period(void) {
	return 160 << (3 - (g_ste.mode & 3));  // cycles for a sample
}

static int sample_size(void) {
	return g_ste.mode & 0x80 ? 1 : 2;
}

static int32_t sample(uint32_t a) {
	if (a + 1 >= st_ram_size) return 0;
	const uint16_t w = st_ram[a >> 1];
	if (sample_size() == 2) return (int8_t)(w >> 8) * g_left + (int8_t)w * g_right;
	return (int8_t)(a & 1 ? w : w >> 8) * (g_left + g_right);
}

// Reads what has been played by a time
static void play_until(int64_t t) {
	const int cycles = period(), size = sample_size();
	while (g_ste.at != g_ste.to && g_ste.at_time + cycles <= t) {
		g_ste.sum += sample(g_ste.at) >> 8;
		g_ste.summed++;
		g_ste.at = (g_ste.at + (uint32_t)size) & 0x3fffff;
		g_ste.at_time += cycles;
	}
}

void st_ste_sound_begin(int64_t at, uint32_t frac, uint32_t rate) {
	g_out_n = 0;
	g_out_at = at;
	g_out_frac = frac;
	g_per_sample = (uint32_t)(((uint64_t)ST_CLOCK << 8) / rate);
}

void st_ste_sound_until(int64_t t) {
	for (;;) {
		const uint32_t cycles = (g_out_frac + g_per_sample) >> 8;
		if (g_out_at + cycles > t) return;
		g_out_at += cycles;
		g_out_frac = (g_out_frac + g_per_sample) & 255;
		if (g_ste.playing) play_until(g_out_at);
		if (g_ste.summed) {
			g_ste.level = g_ste.sum / g_ste.summed;
			g_ste.sum = g_ste.summed = 0;
		} else if (!g_ste.playing) {
			g_ste.level = 0;
		}
		if (g_out_n < sizeof(g_out) / sizeof(g_out[0])) g_out[g_out_n++] = (int16_t)g_ste.level;
	}
}

void st_ste_sound_mix(int16_t* audio, uint32_t n) {
	if (n > g_out_n) n = g_out_n;
	for (uint32_t i = 0; i < n; i++) {
		const int32_t v = (audio[i] * g_ym >> 8) + g_out[i];
		audio[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
	}
}

static void playing(bool on) {
	if (on == g_ste.playing) return;
	const uint8_t before = st_gpip();
	g_ste.playing = on;
	st_gpip_changed(before);
	st_timer_a_input(on);
}

static void find_end(void) {
	const uint32_t bytes = (g_ste.to - g_ste.at) & 0x3fffff;
	g_ste.end_at = g_ste.at_time + (int64_t)(bytes / (uint32_t)sample_size()) * period();
	find_next();
}

static void begin(int64_t t) {
	g_ste.at = g_ste.start & 0x3ffffe;
	g_ste.to = g_ste.end & 0x3ffffe;
	g_ste.at_time = t;
	if (g_ste.at == g_ste.to) {
		if (!(g_ste.ctrl & 2)) {
			g_ste.ctrl = 0;
			find_next();
			return;
		}
		g_ste.at_time += ST_LINE_CYCLES;  // nothing, over and over
	}
	playing(true);
	find_end();
}

static void sound_end(void) {
	const int64_t t = g_ste.end_at;
	st_ste_sound_until(t);
	play_until(t);
	playing(false);
	if (g_ste.ctrl & 2) {
		begin(t);
	} else {
		g_ste.ctrl = 0;
		find_next();
	}
}

static void sound_control(uint8_t v) {
	const bool on = v & 1, was = g_ste.ctrl & 1;
	st_ste_sound_until(st_now());
	g_ste.ctrl = v & 3;
	if (on && !was) begin(st_now());
	if (!on && was) {
		playing(false);
		find_next();
	}
}

static uint32_t sound_counter(void) {
	if (!g_ste.playing) return g_ste.start;
	const int64_t passed = st_now() - g_ste.at_time;
	uint32_t n = passed > 0 ? (uint32_t)(passed / period()) * (uint32_t)sample_size() : 0;
	const uint32_t left = (g_ste.to - g_ste.at) & 0x3fffff;
	if (n > left) n = left;
	return (g_ste.at + n) & 0x3ffffe;
}

// The volume control hangs on three wires. A command goes there bit by bit, where
// the mask has a 1: two bits of address, three for what, six for how much.
static void volume_command(void) {
	unsigned cmd = 0;
	int n = 0;
	for (int i = 15; i >= 0; i--) {
		if (g_ste.wire_mask >> i & 1) {
			cmd = cmd << 1 | (g_ste.wire_data >> i & 1);
			n++;
		} else if (n) {
			if (n >= 11 && cmd >> (n - 2) == 2) break;
			cmd = 0;
			n = 0;
		}
	}
	if (n < 11 || cmd >> (n - 2) != 2) return;
	st_ste_sound_until(st_now());
	const uint8_t v = cmd & 63;
	switch (cmd >> 6 & 7) {
		case 0: g_ste.mixing = v & 3; break;
		case 3: g_ste.master = v; break;
		case 4: g_ste.right = v & 31; break;
		case 5: g_ste.left = v & 31; break;
		default: break;  // bass and treble stay as they are
	}
	find_volumes();
}

// While a command is on its way, 8 cycles a bit, both registers show it move.
static int wire_bits(void) {
	const int64_t passed = st_now() - g_ste.wire_from;
	return passed < 0 || passed >= 128 ? 16 : (int)passed / 8;
}

static uint16_t sound_read(uint32_t reg) {
	switch (reg) {
		case 0x00: return g_ste.ctrl;
		case 0x02: return g_ste.start >> 16;
		case 0x04: return g_ste.start >> 8 & 0xff;
		case 0x06: return g_ste.start & 0xff;
		case 0x08: return (uint16_t)(sound_counter() >> 16);
		case 0x0a: return sound_counter() >> 8 & 0xff;
		case 0x0c: return sound_counter() & 0xff;
		case 0x0e: return g_ste.end >> 16;
		case 0x10: return g_ste.end >> 8 & 0xff;
		case 0x12: return g_ste.end & 0xff;
		case 0x20: return g_ste.mode;
		case 0x22: return (uint16_t)((uint32_t)g_ste.wire_data << wire_bits());
		case 0x24: return (uint16_t)((uint32_t)g_ste.wire_mask << wire_bits() | g_ste.wire_mask >> (16 - wire_bits()));
		default: return 0;
	}
}

static uint32_t with(uint32_t old, int shift, uint16_t v) {
	return (old & ~(0xffu << shift)) | (uint32_t)(v & 0xff) << shift;
}

static void sound_write(uint32_t reg, uint16_t v) {
	switch (reg) {
		case 0x00: sound_control((uint8_t)v); break;
		case 0x02: g_ste.start = with(g_ste.start, 16, v & 0x3f); break;
		case 0x04: g_ste.start = with(g_ste.start, 8, v); break;
		case 0x06: g_ste.start = with(g_ste.start, 0, v & 0xfe); break;
		case 0x0e: g_ste.end = with(g_ste.end, 16, v & 0x3f); break;
		case 0x10: g_ste.end = with(g_ste.end, 8, v); break;
		case 0x12: g_ste.end = with(g_ste.end, 0, v & 0xfe); break;
		case 0x20:
			st_ste_sound_until(st_now());
			play_until(st_now());
			g_ste.mode = v & 0x83;
			if (g_ste.playing) find_end();
			break;
		case 0x22:
			if (wire_bits() < 16) break;
			g_ste.wire_data = v;
			g_ste.wire_from = st_now();
			volume_command();
			break;
		case 0x24:
			if (wire_bits() == 16) g_ste.wire_mask = v;
			break;
		default: break;
	}
}

// ---- Blitter ------------------------------------------------------------------------

static uint16_t bus_read(uint32_t a) {
	uint32_t v = 0xffff;
	a &= 0xfffffe;
	if (a < st_ram_size) return st_ram[a >> 1];
	if (a - st_rom_base < st_rom_size) return st_rom[(a - st_rom_base) >> 1];
	if (a >= 0xff8000 && !(a >= 0xff8a00 && a < 0xff8a40)) st_io_read(a, true, &v);
	return (uint16_t)v;
}

static void bus_write(uint32_t a, uint16_t v) {
	a &= 0xfffffe;
	if (a < st_ram_size) {
		if (a >= 8) st_ram[a >> 1] = v;
	} else if (a >= 0xff8000 && !(a >= 0xff8a00 && a < 0xff8a40)) {
		st_io_write(a, true, v);
	}
}

static void source_word(uint16_t v) {
	if (g_ste.src_x < 0)
		g_ste.buffer = g_ste.buffer >> 16 | (uint32_t)v << 16;
	else
		g_ste.buffer = g_ste.buffer << 16 | v;
}

// Goes on until all is done or, if it shares the bus, until it has had its turn.
// Returns how often it used the bus.
static int blit(void) {
	const bool hog = g_ste.blit_ctrl & 0x40, smudge = g_ste.blit_ctrl & 0x20;
	const bool fxsr = g_ste.skew & 0x80, nfsr = g_ste.skew & 0x40;
	const int skew = g_ste.skew & 15, op = g_ste.op & 15, hop = g_ste.hop & 3;
	// These four take no notice of the source, and these no notice of what is there
	const bool source = op != 0 && op != 5 && op != 10 && op != 15 && ((hop & 2) || (hop == 1 && smudge));
	const bool dest = !(op == 0 || op == 3 || op == 12 || op == 15);
	int line = g_ste.blit_ctrl & 15, used = 0;
	while (g_ste.y_count && (hog || used < SHARED_ACCESSES)) {
		const bool first = g_ste.x_count == g_ste.x_all, last = g_ste.x_count == 1;
		const bool skip = nfsr && last && !first;  // the last word isn't read
		const uint16_t mask = g_ste.mask[first ? 0 : last ? 2 : 1];
		if (source) {
			if (first && fxsr) {
				source_word(g_ste.bus = bus_read(g_ste.src));
				g_ste.src += (uint32_t)(int32_t)g_ste.src_x;
				used++;
			}
			if (!skip) {
				source_word(g_ste.bus = bus_read(g_ste.src));
				g_ste.src += (uint32_t)(int32_t)(last || (nfsr && g_ste.x_count == 2) ? g_ste.src_y : g_ste.src_x);
				used++;
			}
		}
		uint16_t there = 0;
		if (dest || mask != 0xffff) {
			there = g_ste.bus = bus_read(g_ste.dst);
			used++;
		}
		if (nfsr && last) source_word(g_ste.bus);
		const uint16_t from = (uint16_t)(g_ste.buffer >> skew);
		uint16_t s = hop & 2 ? from : 0xffff;
		if (hop & 1) s &= g_ste.halftone[smudge ? from & 15 : line];
		// The operation's bits say what comes of a 1 or 0 with a 1 or 0 that is there
		uint16_t v = 0;
		if (op & 1) v |= s & there;
		if (op & 2) v |= s & (uint16_t)~there;
		if (op & 4) v |= (uint16_t)~s & there;
		if (op & 8) v |= (uint16_t)~s & (uint16_t)~there;
		v = (uint16_t)((v & mask) | (there & ~mask));
		bus_write(g_ste.dst, g_ste.bus = v);
		used++;
		if (nfsr && last) source_word(g_ste.bus);
		if (last) {
			g_ste.dst += (uint32_t)(int32_t)g_ste.dst_y;
			g_ste.x_count = g_ste.x_all;
			g_ste.y_count--;
			line = (line + (g_ste.dst_y < 0 ? 15 : 1)) & 15;
		} else {
			g_ste.dst += (uint32_t)(int32_t)g_ste.dst_x;
			g_ste.x_count--;
		}
	}
	g_ste.src &= 0xfffffe;
	g_ste.dst &= 0xfffffe;
	g_ste.blit_ctrl = (uint8_t)((g_ste.blit_ctrl & 0xf0) | line);
	return used;
}

static void blit_irq(bool on) {
	if (on == g_ste.blit_irq) return;
	const uint8_t before = st_gpip();
	g_ste.blit_irq = on;
	st_gpip_changed(before);
}

static void blit_turn(void) {
	st_bus_taken(blit() * 4 + 8);  // it takes 4 cycles to get the bus, and 4 to give it back
	if (g_ste.y_count) {
		g_ste.blit_next = st_now() + SHARED_CYCLES;
	} else {
		g_ste.blit_ctrl &= 0x3f;
		g_ste.blit_next = NEVER;
		blit_irq(true);
	}
	find_next();
}

static void blit_control(uint8_t v) {
	const bool busy = g_ste.blit_ctrl & 0x80;
	g_ste.blit_ctrl = (uint8_t)((v & 0xef) | (busy ? 0x80 : 0));  // it can't be stopped, only paused
	if (!(v & 0x80)) {
		if (busy) {
			g_ste.blit_next = NEVER;
			find_next();
		}
		return;
	}
	if (!busy) blit_irq(false);
	blit_turn();  // also at once if the CPU gives up its own turn
}

static uint16_t blit_read(uint32_t reg) {
	if (reg < 0x20) return g_ste.halftone[reg >> 1];
	switch (reg) {
		case 0x20: return (uint16_t)g_ste.src_x;
		case 0x22: return (uint16_t)g_ste.src_y;
		case 0x24: return g_ste.src >> 16;
		case 0x26: return (uint16_t)g_ste.src;
		case 0x28:
		case 0x2a:
		case 0x2c: return g_ste.mask[(reg - 0x28) >> 1];
		case 0x2e: return (uint16_t)g_ste.dst_x;
		case 0x30: return (uint16_t)g_ste.dst_y;
		case 0x32: return g_ste.dst >> 16;
		case 0x34: return (uint16_t)g_ste.dst;
		case 0x36: return (uint16_t)g_ste.x_count;
		case 0x38: return (uint16_t)g_ste.y_count;
		case 0x3a: return (uint16_t)(g_ste.hop << 8 | g_ste.op);
		case 0x3c: return (uint16_t)(g_ste.blit_ctrl << 8 | g_ste.skew);
		default: return 0;
	}
}

static void blit_write(uint32_t reg, uint16_t v) {
	if (reg < 0x20) {
		g_ste.halftone[reg >> 1] = v;
		return;
	}
	switch (reg) {
		case 0x20: g_ste.src_x = (int16_t)(v & 0xfffe); break;
		case 0x22: g_ste.src_y = (int16_t)(v & 0xfffe); break;
		case 0x24: g_ste.src = (g_ste.src & 0xffff) | (uint32_t)(v & 0xff) << 16; break;
		case 0x26: g_ste.src = (g_ste.src & 0xff0000) | (v & 0xfffe); break;
		case 0x28:
		case 0x2a:
		case 0x2c: g_ste.mask[(reg - 0x28) >> 1] = v; break;
		case 0x2e: g_ste.dst_x = (int16_t)(v & 0xfffe); break;
		case 0x30: g_ste.dst_y = (int16_t)(v & 0xfffe); break;
		case 0x32: g_ste.dst = (g_ste.dst & 0xffff) | (uint32_t)(v & 0xff) << 16; break;
		case 0x34: g_ste.dst = (g_ste.dst & 0xff0000) | (v & 0xfffe); break;
		case 0x36: g_ste.x_all = g_ste.x_count = v ? v : 0x10000; break;
		case 0x38: g_ste.y_count = v ? v : 0x10000; break;
		default: break;
	}
}

// ---- Registers ------------------------------------------------------------------------

bool st_ste_answers(uint32_t a) {
	return g_ste.on && ((a >= 0xff8900 && a < 0xff8940) || (a >= 0xff8a00 && a < 0xff8a40) || (a >= 0xff9200 && a < 0xff9224));
}

static uint16_t read_word(uint32_t a) {
	if (a < 0xff8a00) return sound_read(a - 0xff8900);
	if (a < 0xff9000) return blit_read(a - 0xff8a00);
	return a < 0xff9210 ? 0xffff : 0;  // two more ports for joysticks, with nothing in them
}

uint32_t st_ste_read(uint32_t a, bool word) {
	const uint16_t v = read_word(a & ~1u);
	return word ? v : a & 1 ? v & 0xff : v >> 8;
}

void st_ste_write(uint32_t a, bool word, uint32_t v) {
	const uint32_t even = a & ~1u;
	if (a < 0xff8a00) {
		if (word || (a & 1) || even >= 0xff8922) {
			if (!word && even >= 0xff8922) v = a & 1 ? (read_word(even) & 0xff00) | v : (read_word(even) & 0xff) | v << 8;
			sound_write(even - 0xff8900, (uint16_t)v);
		}
	} else if (a < 0xff9000) {
		if (even < 0xff8a3a) {
			if (!word) v = a & 1 ? (read_word(even) & 0xff00) | v : (read_word(even) & 0xff) | v << 8;
			blit_write(even - 0xff8a00, (uint16_t)v);
			return;
		}
		// Two registers of a byte each. The first of the last pair starts it.
		if (word || (a & 1)) *(even == 0xff8a3a ? &g_ste.op : &g_ste.skew) = v & (even == 0xff8a3a ? 0x0f : 0xcf);
		if (word) v >>= 8;
		if (word || !(a & 1)) {
			if (even == 0xff8a3a) g_ste.hop = v & 3;
			else if (even == 0xff8a3c) blit_control((uint8_t)v);
		}
	}
}

void st_ste_due(void) {
	if (g_ste.playing && g_ste.end_at <= st_now()) sound_end();
	if (g_ste.blit_next <= st_now()) blit_turn();
}

void st_ste_reset(void) {
	const bool on = g_ste.on;
	memset(&g_ste, 0, sizeof(g_ste));
	g_ste.on = on;
	g_ste.blit_next = NEVER;
	g_ste.wire_from = -128;
	g_ste.mixing = 1;
	g_ste.master = 40;
	g_ste.left = g_ste.right = 20;
	g_ste.x_all = g_ste.x_count = 0x10000;
	find_volumes();
	find_next();
}

st_ste_t st_ste(void) {
	return g_ste;
}

void st_set_ste(const st_ste_t* s) {
	g_ste = *s;
	st_find_steps();
	const int64_t t = st_now();
	// The file may be damaged
	g_ste.line_scroll &= 15;
	g_ste.scroll &= 15;
	g_ste.at &= 0x3fffff;
	g_ste.to &= 0x3ffffe;
	if ((g_ste.to - g_ste.at) & (uint32_t)(sample_size() - 1)) g_ste.at &= 0x3ffffe;
	if (g_ste.at_time < t - ST_CLOCK || g_ste.at_time > t + ST_CLOCK) g_ste.at_time = t;
	if (g_ste.blit_next != NEVER && (g_ste.blit_next < t - ST_CLOCK || g_ste.blit_next > t + ST_CLOCK)) g_ste.blit_next = t;
	if (g_ste.x_count < 1 || g_ste.x_count > 0x10000) g_ste.x_count = 1;
	if (g_ste.x_all < 1 || g_ste.x_all > 0x10000) g_ste.x_all = 1;
	if (g_ste.y_count > 0x10000) g_ste.y_count = 0;
	find_volumes();
	if (g_ste.playing) find_end();
	find_next();
}
