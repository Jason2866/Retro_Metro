// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// Atari ST in Retro_Metro: a prototype (st.h says what is missing).
//
// Games are disk images, .st, .msa or .stx (originals with their copy
// protection), also in a .zip, which may have all disks of a game. Disks are in
// memory: what a game writes to them is gone when the game ends. The second disk is
// in drive B from the start.
//
// The operating system isn't part of Retro_Metro. It is read from the card:
// /bios, whatever the file's name: TOS 1.04 UK if it is there. The in-game menu
// lists all that were found ("TOS version"), and the choice is kept for the game,
// beside its saves (<game>.tos). Oxyd, for one, needs a German one. TOS 1.0x and
// 2.06 work, and so does the free EmuTOS (its 192 KB images, etos192uk.img).
// The monitor, color or monochrome, is chosen and kept in the same way.
// A save state only continues properly with the TOS that it was saved with.
//
// The controller is the mouse at first: the D-pad moves it, A and B are its
// buttons. R changes to the joystick in port 1 and back. X is Space, Y is
// Return, Start is F1, Select is Escape. L puts the next disk into drive A, and
// so does Print Screen on a USB keyboard. With Select held
// the buttons are the digits, as for the Spectrum: 1 2 3 4 around the D-pad from
// the top, A 5, B 6, X 7, Y 8, L 9, R 0.
//
// With "Pinball keys" in the in-game menu it is keys instead: L and R are the two
// Shifts, the D-pad the arrows, A is Space, and Select held gives F1 to F10.
// A USB mouse is the mouse at any time, also while the controller is the joystick.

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

// A USB mouse: how far it has moved since the last call, and its buttons: 1 left,
// 2 right. From any thread; the buttons stay until the next call.
void rm_st_mouse(int dx, int dy, uint8_t buttons);
// While the menu is open: nothing of it is left for when the game goes on.
void rm_st_mouse_forget(void);

#ifdef __cplusplus
}
#endif

#endif  // RM_ST_H
