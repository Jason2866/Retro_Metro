// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "input/rm_keyboard.h"

#include <string.h>

#include "machines/rm_machine.h"
#include "machines/zx/rm_zx.h"

namespace {

const struct {
	uint8_t usage;
	uint32_t button;
} KEYS[] = {
	{0x52, RM_BTN_UP},     {0x51, RM_BTN_DOWN},   {0x50, RM_BTN_LEFT},  {0x4f, RM_BTN_RIGHT},
	{0x28, RM_BTN_A},      {0x58, RM_BTN_A},      {0x1d, RM_BTN_A},  // Enter, keypad Enter, Z
	{0x29, RM_BTN_B},      {0x1b, RM_BTN_B},      {0x2a, RM_BTN_B},  // Esc, X, Backspace
	{0x16, RM_BTN_X},      {0x04, RM_BTN_Y},                         // S, A: beside X and Z, as a SNES pad's top row
	{0x14, RM_BTN_L},      {0x4b, RM_BTN_L},                         // Q, Page Up
	{0x1a, RM_BTN_R},      {0x4e, RM_BTN_R},                         // W, Page Down
	{0x2c, RM_BTN_START},  {0x10, RM_BTN_START},                     // Space, M
	{0x2b, RM_BTN_SELECT},                                           // Tab
	{0x0b, RM_BTN_MENU},   {0x4a, RM_BTN_MENU},   {0x3a, RM_BTN_MENU},  // H, Home, F1
};

const uint8_t HOME = 0x4a, F1 = 0x3a;

}  // namespace

bool rm_keyboard_decode(const uint8_t* r, uint16_t len, rm_keyboard_t* keys) {
	if (len < 8 || r[2] == 0x01) return false;
	keys->modifiers = r[0];
	for (int i = 0; i < 6; i++) keys->usages[i] = r[2 + i] > 0x03 ? r[2 + i] : 0;  // 1-3: errors
	return true;
}

char rm_keyboard_char(uint8_t u, uint8_t modifiers, int layout) {
	const bool shift = modifiers & 0x22, german = layout == 1;
	if (german && (modifiers & 0x40)) {  // Alt Gr
		switch (u) {
			case 0x14: return '@';
			case 0x24: return '{';
			case 0x25: return '[';
			case 0x26: return ']';
			case 0x27: return '}';
			case 0x2d: return '\\';
			case 0x30: return '~';
			case 0x64: return '|';
		}
		return 0;
	}
	if (u >= 0x04 && u <= 0x1d) {
		if (german && (u == 0x1c || u == 0x1d)) u ^= 0x01;  // Y and Z change places
		return (char)((shift ? 'A' : 'a') + u - 0x04);
	}
	if (u >= 0x59 && u <= 0x61) return (char)('1' + u - 0x59);  // the keypad
	switch (u) {
		case 0x2c: return ' ';
		case 0x54: return '/';
		case 0x55: return '*';
		case 0x56: return '-';
		case 0x57: return '+';
		case 0x62: return '0';
		case 0x63: return '.';
	}
	// 0x1e to 0x38, plain then shifted. A space: no key, or no ASCII character
	// (Enter to the space bar, and the German umlauts and accents).
	static const char* const TABLE[2][2] = {
		{"1234567890     -=[]\\\\;'`,./", "!@#$%^&*()     _+{}||:\"~<>?"},
		{"1234567890        +##  ^,.-", "!\" $%&/()=     ?` *''   ;:_"},
	};
	char c = 0;
	if (u >= 0x1e && u <= 0x38) c = TABLE[german][shift][u - 0x1e];
	if (german && u == 0x64) c = shift ? '>' : '<';
	return c == ' ' ? 0 : c;
}

uint32_t rm_keyboard_update(const rm_keyboard_t* keys, rm_keyboard_mode_t mode, int layout, void (*type)(char c)) {
	static const rm_keyboard_t NONE = {};
	static rm_keyboard_t before;
	static rm_keyboard_mode_t was = RM_KEYBOARD_PAD;
	static bool wait_release;
	if (mode != was) {
		was = mode;
		wait_release = true;
		rm_zx_keyboard(0, NONE.usages);
	}
	if (wait_release) {
		before = *keys;
		if (memcmp(keys, &NONE, sizeof(NONE))) return 0;
		wait_release = false;
	}
	uint32_t m = 0;
	if (mode == RM_KEYBOARD_SPECTRUM) {
		rm_zx_keyboard(keys->modifiers, keys->usages);
		for (uint8_t u : keys->usages)
			if (u == HOME || u == F1) m = RM_BTN_MENU;
		return m;
	}
	if (mode == RM_KEYBOARD_TEXT) {
		for (uint8_t u : keys->usages) {
			if (!u) continue;
			if (u >= 0x4f && u <= 0x52) {  // the arrows
				for (const auto& k : KEYS)
					if (k.usage == u) m |= k.button;
				continue;
			}
			if (memchr(before.usages, u, sizeof(before.usages))) continue;
			const char c = u == 0x28 || u == 0x58 ? '\n' : u == 0x29 ? 0x1b : u == 0x2a ? '\b'
			                                              : rm_keyboard_char(u, keys->modifiers, layout);
			if (c && type) type(c);
		}
		before = *keys;
		return m;
	}
	for (uint8_t u : keys->usages)
		for (const auto& k : KEYS)
			if (u && k.usage == u) m |= k.button;
	return m;
}
