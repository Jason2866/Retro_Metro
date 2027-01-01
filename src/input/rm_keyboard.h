// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// A USB keyboard, two ways: it stands in for a controller in the menus and
// in games, and in a ZX Spectrum, Atari ST or Amiga game it is that computer's keyboard.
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
// In an Atari ST game F12 and Home do, since games use F1, and F11 switches the
// controller between mouse and joystick. The other keys go to
// rm_st_keyboard() (src/machines/st/rm_st.h). The same in an Amiga game, with
// rm_amiga_keyboard() (src/machines/amiga/rm_amiga.h).
//
// While the launcher asks for a text (a password, a program's name) it types.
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

// What the keyboard is for right now.
typedef enum {
	RM_KEYBOARD_PAD,       // a controller
	RM_KEYBOARD_SPECTRUM,  // a ZX Spectrum game's keyboard
	RM_KEYBOARD_ATARI_ST,  // an Atari ST's
	RM_KEYBOARD_AMIGA,     // an Amiga's
	RM_KEYBOARD_TEXT,      // typing into the launcher's text field
} rm_keyboard_mode_t;

// Every input tick, with the keys held now: the controller buttons they
// press. When the mode changes, keys still held are ignored until all are up.
// For RM_KEYBOARD_TEXT, `type` gets each key once as it goes down: ASCII,
// '\n' (Enter), '\b' (Backspace), 0x1b (Esc); the arrows stay buttons.
// `layout`: the "input.keyboard" setting.
uint32_t rm_keyboard_update(const rm_keyboard_t* keys, rm_keyboard_mode_t mode, int layout, void (*type)(char c));

// The ASCII character of a key with these modifiers (Shift; Alt Gr on the
// German layout), 0 if it has none. `layout` 0: American, 1: German, 2: German on
// an Apple keyboard, or one in Apple mode. There the keys ^ and < report each other's
// usage; rm_keyboard_update() puts that right for everything behind it. And Option,
// on either side, takes the place of Alt Gr, with the Mac's characters.
char rm_keyboard_char(uint8_t usage, uint8_t modifiers, int layout);

#ifdef __cplusplus
}
#endif

#endif  // RM_KEYBOARD_H
