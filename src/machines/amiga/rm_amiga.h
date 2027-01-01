// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The Amiga 500 as a system: disks (.adf or .adz, or a zip with all of a game's), the
// Kickstart from /bios, a controller as joystick or mouse, a USB keyboard and mouse.

#ifndef RM_AMIGA_H
#define RM_AMIGA_H

#include <stdint.h>

#include "machines/rm_machine.h"

#ifdef __cplusplus
extern "C" {
#endif

const rm_machine_t* rm_amiga_machine(void);

// A USB keyboard: the modifier byte and up to six usages, as rm_keyboard_t has
// them. F11 switches the controller between joystick and mouse, Print Screen
// puts the next disk in. From any task.
void rm_amiga_keyboard(uint8_t modifiers, const uint8_t usages[6]);

// A USB mouse: how far it moved, and its buttons (1 left, 2 right). From any task.
void rm_amiga_mouse(int dx, int dy, uint8_t buttons);
void rm_amiga_mouse_forget(void);  // not for this game

#ifdef __cplusplus
}
#endif

#endif  // RM_AMIGA_H
