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

uint32_t rm_keyboard_update(const rm_keyboard_t* keys, bool spectrum) {
	static const rm_keyboard_t NONE = {};
	static bool was_spectrum, wait_release;
	if (spectrum != was_spectrum) {
		was_spectrum = wait_release = spectrum;
		rm_zx_keyboard(0, NONE.usages);
	}
	uint32_t m = 0;
	if (spectrum) {
		if (wait_release) {
			if (memcmp(keys, &NONE, sizeof(NONE))) return 0;
			wait_release = false;
		}
		rm_zx_keyboard(keys->modifiers, keys->usages);
		for (uint8_t u : keys->usages)
			if (u == HOME || u == F1) m = RM_BTN_MENU;
		return m;
	}
	for (uint8_t u : keys->usages)
		for (const auto& k : KEYS)
			if (u && k.usage == u) m |= k.button;
	return m;
}
