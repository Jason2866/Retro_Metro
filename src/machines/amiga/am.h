// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// An Amiga 500 (PAL, OCS) with 512 KB chip RAM and 512 KB slow RAM

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Memory: 16 bit words in the host's byte order
extern uint16_t *am_chip, *am_slow, *am_rom;
extern uint32_t am_chip_size, am_slow_size;
// Fast RAM on an expansion board, or NULL. Kickstart decides where it is: until then its
// size is 0.
extern uint16_t* am_fast;
extern uint32_t am_fast_base, am_fast_size;

// Writes or reads n bytes of a state
typedef bool (*am_io_t)(void* ctx, void* data, size_t n);

// am_cpu.c. Times are in the CPU's cycles, two for each color clock.
bool am_cpu_init(void);
void am_cpu_free(void);
void am_cpu_reset(void);
int am_cpu_run(int cycles);  // returns what it took
int am_cpu_elapsed(void);    // in this run
int am_cpu_access(void);     // the same, up to the last access of the instruction
void am_cpu_cut(void);       // ends the run after this instruction
void am_cpu_irq(unsigned level);
uint32_t am_cpu_register(int n);  // D0 to D7, A0 to A7, PC
bool am_cpu_state(am_io_t io, void* ctx, bool load);

// am_machine.c, for the CPU
unsigned am_io_read(unsigned address, bool word);
void am_io_write(unsigned address, bool word, unsigned value);
int am_int_ack(int level);
void am_reset_devices(void);

enum { AM_LINES = 284, AM_WIDTH = 360, AM_RATE = 32000, AM_DISK_SIZE = 901120 };

bool am_init(void);
bool am_kickstart(const uint8_t* data, size_t size);  // 256 or 512 KB; then am_switch_on()
void am_switch_on(void);  // with empty memory. The disks stay in.
void am_free(void);
void am_reset(void);
void am_insert(int drive, uint8_t* adf);  // AM_DISK_SIZE bytes, which stay the caller's; NULL: no disk
// DF1, beside the built-in DF0. Without it nothing may be inserted there. The Amiga sees
// a change when it starts.
void am_second_drive(bool there);
bool am_has_second_drive(void);

// The same for 4 MB of fast RAM. False: there is no memory for it.
bool am_fast_ram(bool there);

// What the program writes goes into the image. The caller has this function, which is
// called before a track of the disk in that drive changes. False: it stays as it is.
bool am_disk_write(int drive, int track);
enum { AM_TRACKS = 160, AM_TRACK_WORDS = 6334, AM_TRACK_SIZE = AM_DISK_SIZE / AM_TRACKS };

// Runs one picture. pixels: RGB565, AM_LINES lines of 2 * AM_WIDTH; NULL: don't draw.
// Returns the width, AM_WIDTH or twice that.
int am_frame(uint16_t* pixels);
bool am_disk_reading(void);  // in the last picture
bool am_disk_motor(void);    // of any drive
bool am_input_read(void);    // the program looked at a button in the last picture
int am_sound(int16_t* samples, int max);  // what the last picture had

// Between two pictures. Before loading, am_insert() the disks that were there. If it
// fails then, half of the state is in, and only am_reset() helps.
bool am_state(am_io_t io, void* ctx, bool load);
// The same for a write that is going on; the states of the first version don't have it
bool am_state_writing(am_io_t io, void* ctx, bool load);
// And for DF1, since the third version. It has to be there, or not, as in the state.
bool am_state_second(am_io_t io, void* ctx, bool load);

// And for the fast RAM, since the fourth version: this, and the pages with something in them
enum { AM_FAST_BYTES = 4 << 20, AM_FAST_PAGE = 4096 };
typedef struct {
	uint32_t on, base;
	uint8_t pages[AM_FAST_BYTES / AM_FAST_PAGE / 8];
} am_fast_t;
bool am_state_fast(am_io_t io, void* ctx, bool load);

void am_key(unsigned code, bool down);  // the Amiga's key codes
enum { AM_UP = 1, AM_DOWN = 2, AM_LEFT = 4, AM_RIGHT = 8, AM_FIRE = 16 };
void am_joystick(unsigned directions);
void am_mouse(int dx, int dy, bool left, bool right);

#ifdef __cplusplus
}
#endif
