// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The ST's hard disk: drive C, a file on the card with one FAT16 file system.
// There is no controller to emulate. A small driver sits in the cartridge port,
// where every TOS looks for programs to start, and hands TOS's disk calls
// for drive C over to the functions here.

#ifndef ST_HARD_H
#define ST_HARD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opens the file; if it isn't there, makes an empty one. NULL, or what is wrong.
// The ST sees the drive after a reset.
const char* st_hard_open(const char* path);
void st_hard_close(void);
bool st_hard_on(void);
// Makes sure that everything written is on the card. False: there was nothing.
bool st_hard_sync(void);

// What a saved state needs. The disk's contents aren't in it.
typedef struct {
	uint32_t on;
	uint32_t old[3];  // TOS's own functions, for the other drives
} st_hard_t;
st_hard_t st_hard_state(void);
void st_hard_set_state(const st_hard_t* s);  // TOS then reads the directories again

// A word from the cartridge port. pc and sp are the CPU's.
uint16_t st_hard_cartridge(uint32_t a, uint32_t pc, uint32_t sp);

#ifdef __cplusplus
}
#endif

#endif  // ST_HARD_H
