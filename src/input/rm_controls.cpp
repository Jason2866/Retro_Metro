// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "input/rm_controls.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "input/usb_gamepad_decode.h"
#include "machines/rm_machine.h"
#include "settings/rm_settings.h"

namespace {

// ---- Each system's buttons ---------------------------------------------------------

#define DPAD                                                                        \
	{"up", "Up", RM_BTN_UP, RM_BTN_UP}, {"down", "Down", RM_BTN_DOWN, RM_BTN_DOWN}, \
		{"left", "Left", RM_BTN_LEFT, RM_BTN_LEFT}, {                               \
		"right", "Right", RM_BTN_RIGHT, RM_BTN_RIGHT                                \
	}

const rm_control_t NES[] = {
	DPAD,
	{"a", "A", RM_BTN_A, RM_BTN_A},
	{"b", "B", RM_BTN_B, RM_BTN_B},
	{"start", "Start", RM_BTN_START, RM_BTN_START},
	{"select", "Select", RM_BTN_SELECT, RM_BTN_SELECT},
};

// The Game Boy's buttons are named and placed as the NES's.
#define GB NES

// Button 1 on the left, Button 2 on the right: B and A on a modern pad.
const rm_control_t SMS[] = {
	DPAD,
	{"1", "Button 1", RM_BTN_B, RM_BTN_B},
	{"2", "Button 2", RM_BTN_A, RM_BTN_A},
	{"pause", "Pause", RM_BTN_START, RM_BTN_START},  // on the console, not the pad
};

const rm_control_t GG[] = {
	DPAD,
	{"1", "Button 1", RM_BTN_B, RM_BTN_B},
	{"2", "Button 2", RM_BTN_A, RM_BTN_A},
	{"start", "Start", RM_BTN_START, RM_BTN_START},
};

// The TurboGrafx-16 pad: II on the left, I on the right.
const rm_control_t PCE[] = {
	DPAD,
	{"1", "I", RM_BTN_A, RM_BTN_A},
	{"2", "II", RM_BTN_B, RM_BTN_B},
	{"run", "Run", RM_BTN_START, RM_BTN_START},
	{"select", "Select", RM_BTN_SELECT, RM_BTN_SELECT},
};

// A, B, C in a row: on a modern pad, the left, bottom and right face
// buttons, with the shoulders as a second way to reach A and C.
const rm_control_t MD[] = {
	DPAD,
	{"a", "A", RM_BTN_Y, RM_BTN_Y | RM_BTN_L},
	{"b", "B", RM_BTN_B, RM_BTN_B},
	{"c", "C", RM_BTN_A, RM_BTN_A | RM_BTN_R},
	{"start", "Start", RM_BTN_START, RM_BTN_START},
};

const rm_control_t SNES[] = {
	DPAD,
	{"a", "A", RM_BTN_A, RM_BTN_A},
	{"b", "B", RM_BTN_B, RM_BTN_B},
	{"x", "X", RM_BTN_X, RM_BTN_X},
	{"y", "Y", RM_BTN_Y, RM_BTN_Y},
	{"l", "L", RM_BTN_L, RM_BTN_L},
	{"r", "R", RM_BTN_R, RM_BTN_R},
	{"start", "Start", RM_BTN_START, RM_BTN_START},
	{"select", "Select", RM_BTN_SELECT, RM_BTN_SELECT},
};

// The joystick's one button, and the console's switches.
const rm_control_t A2600[] = {
	DPAD,
	{"fire", "Fire", RM_BTN_A, RM_BTN_A | RM_BTN_B},
	{"reset", "Game Reset", RM_BTN_START, RM_BTN_START},
	{"select", "Game Select", RM_BTN_SELECT, RM_BTN_SELECT},
	{"diff_l", "Left difficulty A", RM_BTN_L, RM_BTN_L},
	{"diff_r", "Right difficulty A", RM_BTN_R, RM_BTN_R},
};

// Coin and the start buttons, the joystick, and the one action button
// (Fire, Jump, Pepper). src/machines/arcade reads these bits.
const rm_control_t ARCADE[] = {
	DPAD,
	{"action", "Button 1", RM_BTN_A, RM_BTN_A | RM_BTN_B},
	{"coin", "Coin", RM_BTN_SELECT, RM_BTN_SELECT},
	{"start", "1 Player Start", RM_BTN_START, RM_BTN_START},
	{"start2", "2 Player Start", RM_BTN_X, RM_BTN_X},
};

// The Kempston joystick, and the keys games ask for most. "Numbers" held
// turns the others into the digits, for menus ("4 Kempston, 5 Start"):
// src/machines/zx/rm_zx.cpp.
const rm_control_t ZX[] = {
	DPAD,
	{"fire", "Fire", RM_BTN_A, RM_BTN_A},
	{"space", "Space", RM_BTN_B, RM_BTN_B},
	{"3", "3", RM_BTN_X, RM_BTN_X},
	{"0", "0", RM_BTN_Y, RM_BTN_Y},
	{"1", "1", RM_BTN_L, RM_BTN_L},
	{"2", "2", RM_BTN_R, RM_BTN_R},
	{"enter", "Enter", RM_BTN_START, RM_BTN_START},
	{"numbers", "Numbers (hold)", RM_BTN_SELECT, RM_BTN_SELECT},
};

// The mouse or the joystick, and the keys games ask for most. "Esc" held turns
// the others into the digits: src/machines/st/rm_st.cpp.
const rm_control_t ST[] = {
	DPAD,
	{"fire", "Fire / left click", RM_BTN_A, RM_BTN_A},
	{"right_click", "Right click", RM_BTN_B, RM_BTN_B},
	{"space", "Space", RM_BTN_X, RM_BTN_X},
	{"return", "Return", RM_BTN_Y, RM_BTN_Y},
	{"disk", "Next disk", RM_BTN_L, RM_BTN_L},
	{"joystick", "Joystick / mouse", RM_BTN_R, RM_BTN_R},
	{"f1", "F1", RM_BTN_START, RM_BTN_START},
	{"escape", "Esc, digits (hold)", RM_BTN_SELECT, RM_BTN_SELECT},
};

// The joystick, or the mouse: src/machines/amiga/rm_amiga.cpp.
const rm_control_t AMIGA[] = {
	DPAD,
	{"fire", "Fire / left click", RM_BTN_A, RM_BTN_A},
	{"click", "Fire + left click / right click", RM_BTN_B, RM_BTN_B},
	{"space", "Space", RM_BTN_X, RM_BTN_X},
	{"return", "Return", RM_BTN_Y, RM_BTN_Y},
	{"disk", "Next disk", RM_BTN_L, RM_BTN_L},
	{"joystick", "Joystick / mouse", RM_BTN_R, RM_BTN_R},
	{"f1", "F1", RM_BTN_START, RM_BTN_START},
	{"escape", "Esc", RM_BTN_SELECT, RM_BTN_SELECT},
};

#define LAYOUT(id, name, t) {id, name, t, sizeof(t) / sizeof(t[0])}
const rm_control_layout_t LAYOUTS[] = {
	LAYOUT("nes", "NES", NES),
	LAYOUT("gb", "Game Boy", GB),
	LAYOUT("gbc", "Game Boy Color", GB),
	LAYOUT("mastersystem", "Master System", SMS),
	LAYOUT("gamegear", "Game Gear", GG),
	LAYOUT("pcengine", "PC Engine", PCE),
	LAYOUT("megadrive", "Genesis", MD),
	LAYOUT("snes", "Super Nintendo", SNES),
	LAYOUT("atari2600", "Atari 2600", A2600),
	LAYOUT("arcade", "Arcade", ARCADE),
	LAYOUT("zxspectrum", "ZX Spectrum", ZX),
	LAYOUT("atarist", "Atari ST", ST),
	LAYOUT("amiga", "Amiga", AMIGA),
};
const size_t LAYOUT_COUNT = sizeof(LAYOUTS) / sizeof(LAYOUTS[0]);
const size_t MAX_CONTROLS = 16;

// ---- Controller buttons ---------------------------------------------------------------

const char* const NAMES[] = {"Up", "Down", "Left", "Right", "A", "B", "L", "R", "Start", "Select", "X", "Y", "Home"};

// Resolved sources per layout, rebuilt when the remaps change.
struct Resolved {
	unsigned gen = ~0u;
	uint32_t src[MAX_CONTROLS];
};
Resolved g_resolved[LAYOUT_COUNT];

void map_key(const rm_control_layout_t* l, size_t i, char* out, size_t cap) {
	snprintf(out, cap, "map.%s.%s", l->system, l->controls[i].key);
}

uint32_t button_by_name(const char* s) {
	for (size_t b = 0; b < sizeof(NAMES) / sizeof(NAMES[0]); b++)
		if (!strcasecmp(NAMES[b], s)) return 1u << b;
	return RM_CONTROL_DEFAULT;  // not a button name: ignore the entry
}

const Resolved& resolved(const rm_control_layout_t* l) {
	Resolved& r = g_resolved[l - LAYOUTS];
	unsigned gen = rm_settings_text_generation();
	if (r.gen == gen) return r;
	for (size_t i = 0; i < l->count && i < MAX_CONTROLS; i++) {
		char key[64];
		map_key(l, i, key, sizeof(key));
		const char* v = rm_settings_get_text(key);
		uint32_t b = !v ? RM_CONTROL_DEFAULT : !strcasecmp(v, "None") ? 0 : button_by_name(v);
		r.src[i] = b == RM_CONTROL_DEFAULT ? l->controls[i].def : b;
	}
	r.gen = gen;
	return r;
}

void list_buttons(uint32_t mask, char* out, size_t cap) {
	size_t n = 0;
	out[0] = 0;
	for (size_t k = 0; k < RM_CONTROLS_BUTTON_COUNT; k++) {
		if (!(mask & RM_CONTROLS_BUTTONS[k])) continue;
		int w = snprintf(out + n, cap - n, "%s%s", n ? ", " : "", rm_controls_button_name(RM_CONTROLS_BUTTONS[k]));
		if (w < 0 || (size_t)w >= cap - n) break;
		n += (size_t)w;
	}
	if (!n) snprintf(out, cap, "None");
}

}  // namespace

const uint32_t RM_CONTROLS_BUTTONS[] = {
	RM_BTN_UP, RM_BTN_DOWN, RM_BTN_LEFT, RM_BTN_RIGHT, RM_BTN_A,     RM_BTN_B,
	RM_BTN_X,  RM_BTN_Y,    RM_BTN_L,    RM_BTN_R,     RM_BTN_START, RM_BTN_SELECT,
};
const size_t RM_CONTROLS_BUTTON_COUNT = sizeof(RM_CONTROLS_BUTTONS) / sizeof(RM_CONTROLS_BUTTONS[0]);

const rm_control_layout_t* rm_controls_for(const char* system) {
	if (!system) return nullptr;
	for (size_t i = 0; i < LAYOUT_COUNT; i++)
		if (!strcmp(LAYOUTS[i].system, system)) return &LAYOUTS[i];
	return nullptr;
}

size_t rm_controls_layout_count(void) {
	return LAYOUT_COUNT;
}
const rm_control_layout_t* rm_controls_layout(size_t i) {
	return i < LAYOUT_COUNT ? &LAYOUTS[i] : nullptr;
}

const char* rm_controls_button_name(uint32_t bit) {
	for (size_t b = 0; b < sizeof(NAMES) / sizeof(NAMES[0]); b++)
		if (bit == 1u << b) return NAMES[b];
	return "?";
}

uint32_t rm_controls_source(const char* system, size_t i) {
	const rm_control_layout_t* l = rm_controls_for(system);
	return l && i < l->count ? resolved(l).src[i] : 0;
}

bool rm_controls_is_default(const char* system, size_t i) {
	const rm_control_layout_t* l = rm_controls_for(system);
	if (!l || i >= l->count) return true;
	char key[64];
	map_key(l, i, key, sizeof(key));
	return !rm_settings_get_text(key);
}

bool rm_controls_set(const char* system, size_t i, uint32_t src) {
	const rm_control_layout_t* l = rm_controls_for(system);
	if (!l || i >= l->count) return false;
	char key[64];
	map_key(l, i, key, sizeof(key));
	if (src == RM_CONTROL_DEFAULT) return rm_settings_set_text(key, nullptr);
	if (src && (src & (src - 1))) return false;  // one button, or none
	return rm_settings_set_text(key, src ? rm_controls_button_name(src) : "None");
}

void rm_controls_step(const char* system, size_t i, int dir) {
	// Positions: 0 Default, 1.. each controller button, then None.
	const int n = (int)RM_CONTROLS_BUTTON_COUNT + 2;
	int pos = 0;
	if (!rm_controls_is_default(system, i)) {
		uint32_t s = rm_controls_source(system, i);
		pos = n - 1;
		for (size_t k = 0; k < RM_CONTROLS_BUTTON_COUNT; k++)
			if (s == RM_CONTROLS_BUTTONS[k]) pos = (int)k + 1;
	}
	pos = ((pos + dir) % n + n) % n;
	rm_controls_set(system, i, pos == 0 ? RM_CONTROL_DEFAULT : pos == n - 1 ? 0 : RM_CONTROLS_BUTTONS[pos - 1]);
}

bool rm_controls_reset(const char* system) {
	const rm_control_layout_t* l = rm_controls_for(system);
	bool changed = false;
	for (size_t i = 0; l && i < l->count; i++) changed |= rm_controls_set(system, i, RM_CONTROL_DEFAULT);
	return changed;
}

void rm_controls_format(const char* system, size_t i, char* out, size_t cap) {
	char b[64];
	list_buttons(rm_controls_source(system, i), b, sizeof(b));
	if (rm_controls_is_default(system, i)) snprintf(out, cap, "Default (%s)", b);
	else snprintf(out, cap, "%s", b);
}

uint32_t rm_controls_apply(const char* system, uint32_t held) {
	const rm_control_layout_t* l = rm_controls_for(system);
	if (!l) return held;
	const Resolved& r = resolved(l);
	uint32_t out = 0;
	for (size_t i = 0; i < l->count; i++)
		if (held & r.src[i]) out |= l->controls[i].bit;
	return out;
}

uint32_t rm_controls_from_pad(uint32_t p, int layout) {
	uint32_t b = 0;
	if (p & USB_PAD_UP) b |= RM_BTN_UP;
	if (p & USB_PAD_DOWN) b |= RM_BTN_DOWN;
	if (p & USB_PAD_LEFT) b |= RM_BTN_LEFT;
	if (p & USB_PAD_RIGHT) b |= RM_BTN_RIGHT;
	if (layout == 1) {  // Xbox: A bottom, B right, X left, Y top
		if (p & USB_PAD_SOUTH) b |= RM_BTN_A;
		if (p & USB_PAD_EAST) b |= RM_BTN_B;
		if (p & USB_PAD_WEST) b |= RM_BTN_X;
		if (p & USB_PAD_NORTH) b |= RM_BTN_Y;
	} else {  // Nintendo: A right, B bottom, X top, Y left
		if (p & USB_PAD_EAST) b |= RM_BTN_A;
		if (p & USB_PAD_SOUTH) b |= RM_BTN_B;
		if (p & USB_PAD_NORTH) b |= RM_BTN_X;
		if (p & USB_PAD_WEST) b |= RM_BTN_Y;
	}
	if (p & (USB_PAD_L1 | USB_PAD_L2)) b |= RM_BTN_L;
	if (p & (USB_PAD_R1 | USB_PAD_R2)) b |= RM_BTN_R;
	if (p & USB_PAD_START) b |= RM_BTN_START;
	if (p & USB_PAD_SELECT) b |= RM_BTN_SELECT;
	if (p & USB_PAD_HOME) b |= RM_BTN_MENU;
	return b;
}
