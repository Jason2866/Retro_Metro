// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// Atari ST in Retro_Metro: a prototype (st.h says what is missing).
//
// Games are disk images, .st, .msa or .stx (originals with their copy
// protection), also in a .zip, which may have all disks of a game. Disks are in
// memory: what a game writes to them is gone when the game ends.
//
// The operating system isn't part of Retro_Metro. It is read from the card:
// /bios/tos.img, or one of the names in rm_st.cpp. TOS 1.0x and 2.06 work, and
// so does the free EmuTOS (its 192 KB images, etos192uk.img).
//
// The controller is the mouse at first: the D-pad moves it, A and B are its
// buttons. R changes to the joystick in port 1 and back. X is Space, Y is
// Return, Start is F1, Select is Escape. L puts in the next disk. With Select held
// the buttons are the digits, as for the Spectrum: 1 2 3 4 around the D-pad from
// the top, A 5, B 6, X 7, Y 8, L 9, R 0.

#ifndef RM_ST_H
#define RM_ST_H

#include "machines/rm_machine.h"

#ifdef __cplusplus
extern "C" {
#endif

const rm_machine_t* rm_st_machine(void);

// The keys held on a USB keyboard, as in its boot report: the modifier byte and
// up to six usage codes (0: none). From any thread; it stays until the next call.
void rm_st_keyboard(uint8_t modifiers, const uint8_t usages[6]);

#ifdef __cplusplus
}
#endif

#endif  // RM_ST_H
