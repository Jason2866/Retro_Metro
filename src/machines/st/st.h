// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// An Atari ST: 68000 at 8 MHz, shifter, MFP 68901, keyboard processor, floppy
// controller and YM2149. A prototype: no blitter, no STE hardware, no border
// effects, and colors change once a line.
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

// ---- st_machine.c, for the adapter ------------------------------------------------

typedef struct {
	const uint8_t* tos;  // the ROM image as in the file, 192 or 256 KB; copied
	size_t tos_size;
	uint32_t ram_size;
	uint32_t sample_rate;
} st_config_t;

bool st_start(const st_config_t* c);  // false: out of memory, or not a TOS
// Another TOS, and the reset that goes with it; the disk stays in the drive.
// False: nothing has changed.
bool st_change_tos(const uint8_t* tos, size_t size);
void st_stop(void);
void st_reset(void);
void st_insert(st_disk_t* d);  // changes the disk in drive A; NULL: takes it out
void st_change_disk(st_disk_t* d);  // the same unseen, for a loaded state
void st_run_frame(bool draw);
const uint16_t* st_frame(uint16_t* w, uint16_t* h);  // RGB565; 320x200 or 640x200
uint32_t st_audio(int16_t* out, uint32_t cap);

#define ST_JOY_UP 0x01
#define ST_JOY_DOWN 0x02
#define ST_JOY_LEFT 0x04
#define ST_JOY_RIGHT 0x08
#define ST_JOY_FIRE 0x80
void st_joystick(uint8_t bits);  // the one in port 1, which games use
bool st_wants_joystick(void);    // the program has switched the mouse off, or asks for the joystick
void st_mouse(int dx, int dy, bool left, bool right);
void st_key(uint8_t scancode, bool down);

typedef bool (*st_io_t)(void* ctx, void* data, size_t n);  // reads or writes n bytes
bool st_state(st_io_t io, void* ctx, bool load);

// ---- Between the two files --------------------------------------------------------

extern uint16_t* st_ram;
extern uint32_t st_ram_size;
extern uint16_t* st_rom;
extern uint32_t st_rom_base, st_rom_size;

bool st_cpu_init(void);
void st_cpu_free(void);
void st_cpu_reset(void);
int st_cpu_run(int cycles);        // returns the cycles used, a few more than asked
int st_cpu_elapsed(void);          // in the current st_cpu_run()
int st_cpu_access(void);           // the same up to where the instruction reads or writes
void st_cpu_done(void);            // its cycles are counted: nothing has elapsed
void st_cpu_cut(void);             // ends it after this instruction
void st_cpu_irq(unsigned level);
size_t st_cpu_context(void* data, bool load);  // data NULL: the size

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
