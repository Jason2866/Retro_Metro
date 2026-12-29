// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

// Sinclair ZX Spectrum 48K and 128K: ESPectrum's core (core/VENDORED.md).
//
// Games are tapes (.tap, .tzx) or snapshots (.z80, .sna), also in a .zip. A
// tape loads by itself: the machine starts, types LOAD "" and plays it, the
// ROM's own blocks at once and other loaders several times faster than real.
//
// The system ROMs are not part of Retro_Metro. They're read from the card:
//   /bios/spectrum48.rom    16 KB
//   /bios/spectrum128.rom   32 KB, for 128K games
//
// A tape runs on the 48K, or on the 128K if its file name has "128" in it or
// the tape itself is made for both ("48K" in the name: on the 48K all the
// same). A snapshot says which machine it is of. A zip with a game's tape
// sides ("... Side A.tzx", "... Side B.tzx") is played as one tape.

#ifndef RM_ZX_H
#define RM_ZX_H

#include <stdint.h>

#include "machines/rm_machine.h"

#ifdef __cplusplus
extern "C" {
#endif

const rm_machine_t* rm_zx_machine(void);

// The keys held on a real keyboard, as in a USB keyboard's boot report: the
// modifier byte and up to six usage codes (0: none). From any thread; it
// stays until the next call. Letters, digits, Enter and Space are the
// Spectrum's own; Shift is Caps Shift, Ctrl Symbol Shift, Esc Break; the
// arrows and Alt are the Kempston joystick and its button.
void rm_zx_keyboard(uint8_t modifiers, const uint8_t usages[6]);

#ifdef __cplusplus
}
#endif

#endif  // RM_ZX_H
