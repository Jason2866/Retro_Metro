// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// An Atari ST: 68000 at 8 MHz, shifter, MFP 68901, keyboard processor, floppy
// controller with two drives and YM2149, with a color or a monochrome monitor.
// It can be an STE as well: st_ste.c has what only that one has.
//
// st_cpu.c is the 68000 and the memory it sees, st_disk.c reads disk images,
// st_machine.c is everything else.
// Memory is kept as 16-bit words in the host's order, so the byte at address a
// is at a ^ 1. That makes the most frequent access, a word, the cheapest.

#ifndef ST_H
#define ST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "machines/st/st_disk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ST_CLOCK 8021248  // Hz
#define ST_LINE_CYCLES 512
#define ST_LINES 313  // a 50 Hz picture
#define ST_FPS ((double)ST_CLOCK / (ST_LINE_CYCLES * ST_LINES))
// The monochrome monitor has more and shorter lines, and 71 pictures a second.
#define MONO_LINE_CYCLES 224
#define MONO_LINES 501
#define MONO_FPS ((double)ST_CLOCK / (MONO_LINE_CYCLES * MONO_LINES))

// ---- st_machine.c, for the adapter ------------------------------------------------

typedef struct {
	const uint8_t* tos;  // the ROM image as in the file, 192 or 256 KB; copied
	size_t tos_size;
	uint32_t ram_size;
	uint32_t sample_rate;
	bool mono;  // the monochrome monitor
	bool ste;
} st_config_t;

bool st_start(const st_config_t* c);  // false: out of memory, or not a TOS
// Another TOS, and the reset that goes with it; the disks stay in the drives.
// False: nothing has changed.
bool st_change_tos(const uint8_t* tos, size_t size);
void st_stop(void);
void st_reset(void);
void st_set_monitor(bool mono);  // and the reset that goes with it, since TOS only looks when it starts
void st_set_model(bool ste);  // the same for the computer itself
void st_insert(int drive, st_disk_t* d);  // changes the disk in drive A (0) or B (1); NULL: takes it out
bool st_drive_runs(void);  // the motor of one of them: until 2 s after the last access
void st_change_disk(int drive, st_disk_t* d);  // the same unseen, for a loaded state
void st_run_frame(bool draw);
void st_frame_size(uint16_t* w, uint16_t* h);        // 320x200, 640x200 or, in monochrome, 640x400
const uint16_t* st_frame(uint16_t* w, uint16_t* h);  // RGB565
uint16_t* st_frame_1bit(void);  // in monochrome, 16 pixels a word, the leftmost in bit 15, 1 is white; else NULL
uint32_t st_audio(int16_t* out, uint32_t cap);

#define ST_JOY_UP 0x01
#define ST_JOY_DOWN 0x02
#define ST_JOY_LEFT 0x04
#define ST_JOY_RIGHT 0x08
#define ST_JOY_FIRE 0x80
void st_joystick(uint8_t bits);  // the one in port 1, which games use
bool st_wants_joystick(void);    // the program has switched the mouse off, or asks for the joystick
bool st_mouse(int dx, int dy, bool left, bool right);  // -127 to 127; false: no room now, try again
bool st_key(uint8_t scancode, bool down);  // false: no room for it now, try again

typedef bool (*st_io_t)(void* ctx, void* data, size_t n);  // reads or writes n bytes
bool st_state(st_io_t io, void* ctx, bool load);

// What came later and isn't in st_state(), so that older states still load
typedef struct {
	int64_t disk_from_b;  // when the disk last put into drive B is there
	uint8_t head_b;       // the track that drive B is at
	bool mono;
} st_more_t;
st_more_t st_more(void);
void st_set_more(const st_more_t* m);

// The same for the STE's own hardware
typedef struct {
	bool on;  // it is an STE

	// Scrolling. The "line" ones are what the line that the picture is at began with
	uint8_t base_low;     // the last byte of where the picture begins
	uint8_t line_offset;  // words that are left out after each line
	uint8_t scroll, line_scroll;    // pixels to the left
	bool left_open;                 // the resolution was high when this line began
	bool prefetch, line_prefetch;   // and one more group of words is read for them
	bool wider, line_wider;         // a trick: the group is read, and shown in the border
	int64_t scroll_at;              // when `scroll` was written
	uint16_t line_extra;            // bytes read or left out after the line

	// Sound
	uint8_t ctrl, mode;
	bool playing;
	uint32_t start, end;  // the registers
	uint32_t at, to;      // what is played, and when `at` comes, and the end
	int64_t at_time, end_at;
	int32_t sum, summed, level;  // read since the last sample that was made, and that one
	uint16_t wire_data, wire_mask;
	int64_t wire_from;
	uint8_t mixing, master, left, right;

	// Blitter
	uint8_t blit_ctrl, skew, hop, op;
	bool blit_irq;
	int64_t blit_next;  // its next turn, if it shares the bus
	uint16_t halftone[16], mask[3], bus;
	int16_t src_x, src_y, dst_x, dst_y;
	uint32_t src, dst, x_all, x_count, y_count, buffer;
} st_ste_t;
st_ste_t st_ste(void);
void st_set_ste(const st_ste_t* s);

// ---- Between the two files --------------------------------------------------------

extern uint16_t* st_ram;
extern uint32_t st_ram_size;
extern uint16_t* st_rom;
extern uint32_t st_rom_base, st_rom_size;

bool st_cpu_init(void);
void st_cpu_free(void);
void st_cpu_reset(void);
int st_cpu_run(int cycles);        // returns the cycles used, a few more than asked
uint32_t st_cpu_d0(void);
int st_cpu_elapsed(void);          // in the current st_cpu_run()
int st_cpu_access(void);           // the same up to where the instruction reads or writes
void st_cpu_done(void);            // its cycles are counted: nothing has elapsed
void st_cpu_use(int cycles);       // they pass, and it does nothing
void st_cpu_cut(void);             // ends it after this instruction
void st_cpu_irq(unsigned level);
size_t st_cpu_context(void* data, bool load);  // data NULL: the size
bool st_cpu_context_usable(const void* data);  // it may come from a damaged file

// Hardware registers. The first two return false where nothing answers, which
// is a bus error.
bool st_io_read(uint32_t a, bool word, uint32_t* v);
bool st_io_write(uint32_t a, bool word, uint32_t v);
int st_int_ack(int level);  // the vector, or -1: autovector
void st_reset_devices(void);

#ifdef __cplusplus
}
#endif

#endif  // ST_H
