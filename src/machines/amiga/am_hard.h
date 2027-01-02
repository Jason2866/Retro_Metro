// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The Amiga's hard disk: DH0, a file on the card with one file system and nothing
// else in it, as other emulators have them (.hdf). No controller is emulated. An
// expansion board has a small driver in its ROM, which Kickstart starts by itself,
// and the driver hands over each request to the functions here.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opens the file; if it isn't there, makes an empty, formatted one. NULL, or what is
// wrong. The Amiga sees the disk when it starts the next time.
const char* am_hard_open(const char* path);
void am_hard_close(void);
bool am_hard_on(void);
// Whether an Amiga can start a system from it: it has an S/Startup-Sequence. Only before
// the Amiga runs.
bool am_hard_has_system(void);
// Writes what is still in memory to the card. False: there was nothing, or it failed.
bool am_hard_sync(void);
bool am_hard_used(void);  // since the last call

// For the machine: the addresses from 0xe80000 to 0xefffff
unsigned am_hard_read(unsigned address, bool word);
void am_hard_write(unsigned address, bool word, unsigned value);
void am_hard_reset(void);

// What Kickstart reads from an expansion board that it hasn't placed yet
unsigned am_board_identity(const uint8_t id[16], unsigned at);

// What a saved state needs. The disk's contents aren't in it, only which ones they were.
typedef struct {
	uint32_t on, base, stamp, frozen;
} am_hard_t;
bool am_hard_state(am_hard_t* s);  // false: what was written isn't on the card
// AmigaDOS in the state has parts of the disk in memory. If the disk isn't as it was
// then, writing would destroy it: until the next start it can only be read.
// Returns whether that is so.
bool am_hard_set_state(const am_hard_t* s);

#ifdef __cplusplus
}
#endif
