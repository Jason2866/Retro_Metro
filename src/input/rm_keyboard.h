// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// A USB keyboard, two ways: it stands in for a controller in the menus and
// in games, and in a ZX Spectrum game it is the Spectrum's keyboard.
//
// As a controller (RM_BTN_*):
//   arrows      D-pad                 Q / W, Page Up / Down   L / R
//   Enter / Z   A  (open, play)       Space / M               Start
//   Esc / X     B  (back)             Tab                     Select
//   S / A       X / Y                 H / Home / F1           Home (in a game, the menu)
//
// In a Spectrum game only F1 and Home do that, for the in-game menu; the
// other keys go to rm_zx_keyboard() (src/machines/zx/rm_zx.h).
//
// Keys are in the form of a boot-protocol keyboard's report: the modifier
// byte and up to six USB usage codes. Board-agnostic.

#ifndef RM_KEYBOARD_H
#define RM_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	uint8_t modifiers;
	uint8_t usages[6];  // 0: none
} rm_keyboard_t;

// Reads a boot-protocol report (modifiers, a reserved byte, six usages).
// False, and *keys is left alone, for one that says nothing about the keys:
// too short, or "too many keys held" (usage 1 in every place).
// Here in the header so that the USB driver can be built without the emulator
// (SelfTest/usb_gamepad_selftest).
static inline bool rm_keyboard_decode(const uint8_t* report, uint16_t len, rm_keyboard_t* keys) {
	if (len < 8 || report[2] == 0x01) return false;
	keys->modifiers = report[0];
	for (int i = 0; i < 6; i++) keys->usages[i] = report[2 + i] > 0x03 ? report[2 + i] : 0;  // 1-3: errors
	return true;
}

// Every input tick, with the keys held now: the controller buttons they
// press. `spectrum`: a ZX Spectrum game has the keyboard. Keys held over
// from the menu when it takes over are not passed on until all are up.
uint32_t rm_keyboard_update(const rm_keyboard_t* keys, bool spectrum);

#ifdef __cplusplus
}
#endif

#endif  // RM_KEYBOARD_H
