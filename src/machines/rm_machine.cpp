// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "machines/rm_machine.h"

#include <stdio.h>
#include <string.h>

#include "machines/gb/rm_gb.h"
#include "machines/nes/rm_nes.h"
#include "machines/pce/rm_pce.h"
#include "machines/a2600/rm_a2600.h"
#include "machines/amiga/rm_amiga.h"
#include "machines/arcade/rm_arcade.h"
#include "machines/gba/rm_gba.h"
#include "machines/md/rm_md.h"
#include "machines/snes/rm_snes.h"
#include "machines/sms/rm_sms.h"
#include "machines/st/rm_st.h"
#include "machines/zx/rm_zx.h"
#include "settings/rm_settings.h"

namespace {

// ---- NES ---------------------------------------------------------------------

void nes_buttons(uint32_t b) {
	uint8_t p = 0;
	if (b & RM_BTN_UP) p |= NES_BTN_UP;
	if (b & RM_BTN_DOWN) p |= NES_BTN_DOWN;
	if (b & RM_BTN_LEFT) p |= NES_BTN_LEFT;
	if (b & RM_BTN_RIGHT) p |= NES_BTN_RIGHT;
	if (b & RM_BTN_A) p |= NES_BTN_A;
	if (b & RM_BTN_B) p |= NES_BTN_B;
	if (b & RM_BTN_START) p |= NES_BTN_START;
	if (b & RM_BTN_SELECT) p |= NES_BTN_SELECT;
	rm_nes_set_pad(p);
}

const char* nes_info() {
	static char s[48];
	snprintf(s, sizeof(s), "mapper %s", rm_nes_mapper());
	return s;
}

const rm_machine_t NES = {
	"NES",
	NES_LCD_W,
	NES_LCD_H,
	RM_NES_FPS,
	rm_nes_start,
	rm_nes_stop,
	nes_buttons,
	rm_nes_run_frame,
	rm_nes_frame,
	rm_nes_audio,
	rm_nes_has_battery,
	rm_nes_save,
	rm_nes_state_save,
	rm_nes_state_load,
	rm_nes_reset,
	nes_info,
	[](const char*) {},
	nullptr,
	nullptr,  // start_file
};

// ---- Game Boy / Game Boy Color ------------------------------------------------------

void gb_buttons(uint32_t b) {
	uint8_t p = 0;
	if (b & RM_BTN_UP) p |= RM_GB_UP;
	if (b & RM_BTN_DOWN) p |= RM_GB_DOWN;
	if (b & RM_BTN_LEFT) p |= RM_GB_LEFT;
	if (b & RM_BTN_RIGHT) p |= RM_GB_RIGHT;
	if (b & RM_BTN_A) p |= RM_GB_A;
	if (b & RM_BTN_B) p |= RM_GB_B;
	if (b & RM_BTN_START) p |= RM_GB_START;
	if (b & RM_BTN_SELECT) p |= RM_GB_SELECT;
	rm_gb_set_pad(p);
}

const char* gb_info() {
	return rm_gb_is_color() ? "Game Boy Color mode" : "Game Boy mode (colorized)";
}

void gb_configure(const char* system_id) {
	rm_gb_set_palette(rm_settings_get_for("game.gb_palette", system_id));
}

const rm_machine_t GB = {
	"Game Boy",      RM_GB_W,     RM_GB_H,      RM_GB_FPS,         rm_gb_start, rm_gb_stop,       gb_buttons,
	rm_gb_run_frame, rm_gb_frame, rm_gb_audio,  rm_gb_has_battery, rm_gb_save,  rm_gb_state_save, rm_gb_state_load,
	rm_gb_reset,     gb_info,     gb_configure, nullptr,           nullptr,  // start_file
};

// ---- Master System / Game Gear ---------------------------------------------------

uint8_t sms_pad(uint32_t b) {
	uint8_t p = 0;
	if (b & RM_BTN_UP) p |= RM_SMS_UP;
	if (b & RM_BTN_DOWN) p |= RM_SMS_DOWN;
	if (b & RM_BTN_LEFT) p |= RM_SMS_LEFT;
	if (b & RM_BTN_RIGHT) p |= RM_SMS_RIGHT;
	if (b & RM_BTN_B) p |= RM_SMS_1;  // left face button
	if (b & RM_BTN_A) p |= RM_SMS_2;  // right face button
	if (b & RM_BTN_START) p |= RM_SMS_START;
	return p;
}

bool sms_start(uint8_t* rom, size_t size, uint32_t rate, const char* save, char* err, size_t cap) {
	return rm_sms_start(rom, size, false, rate, save, err, cap);
}
bool gg_start(uint8_t* rom, size_t size, uint32_t rate, const char* save, char* err, size_t cap) {
	return rm_sms_start(rom, size, true, rate, save, err, cap);
}

const rm_machine_t SMS = {
	"Master System",
	RM_SMS_W,
	RM_SMS_H,
	RM_SMS_FPS,
	sms_start,
	rm_sms_stop,
	[](uint32_t b) { rm_sms_set_pad(sms_pad(b)); },
	rm_sms_run_frame,
	rm_sms_frame,
	rm_sms_audio,
	rm_sms_has_battery,
	rm_sms_save,
	rm_sms_state_save,
	rm_sms_state_load,
	rm_sms_reset,
	rm_sms_info,
	[](const char*) {},
	nullptr,
	nullptr,  // start_file
};

const rm_machine_t GG = {
	"Game Gear",
	RM_GG_W,
	RM_GG_H,
	RM_SMS_FPS,
	gg_start,
	rm_sms_stop,
	[](uint32_t b) { rm_sms_set_pad(sms_pad(b)); },
	rm_sms_run_frame,
	rm_sms_frame,
	rm_sms_audio,
	rm_sms_has_battery,
	rm_sms_save,
	rm_sms_state_save,
	rm_sms_state_load,
	rm_sms_reset,
	rm_sms_info,
	[](const char*) {},
	nullptr,
	nullptr,  // start_file
};

// ---- PC Engine / TurboGrafx-16 ----------------------------------------------------

void pce_buttons(uint32_t b) {
	uint8_t p = 0;
	if (b & RM_BTN_UP) p |= RM_PCE_UP;
	if (b & RM_BTN_DOWN) p |= RM_PCE_DOWN;
	if (b & RM_BTN_LEFT) p |= RM_PCE_LEFT;
	if (b & RM_BTN_RIGHT) p |= RM_PCE_RIGHT;
	if (b & RM_BTN_A) p |= RM_PCE_I;   // right face button
	if (b & RM_BTN_B) p |= RM_PCE_II;  // left face button
	if (b & RM_BTN_START) p |= RM_PCE_RUN;
	if (b & RM_BTN_SELECT) p |= RM_PCE_SELECT;
	rm_pce_set_pad(p);
}

const rm_machine_t PCE_M = {
	"PC Engine",
	256,
	224,
	RM_PCE_FPS,
	rm_pce_start,
	rm_pce_stop,
	pce_buttons,
	rm_pce_run_frame,
	rm_pce_frame,
	rm_pce_audio,
	rm_pce_has_battery,
	rm_pce_save,
	rm_pce_state_save,
	rm_pce_state_load,
	rm_pce_reset,
	rm_pce_info,
	[](const char*) {},
	rm_pce_frame_format,
	nullptr,  // start_file
};

// ---- Genesis / Mega Drive ----------------------------------------------------------

void md_buttons(uint32_t b) {
	uint8_t p = 0;
	if (b & RM_BTN_UP) p |= RM_MD_UP;
	if (b & RM_BTN_DOWN) p |= RM_MD_DOWN;
	if (b & RM_BTN_LEFT) p |= RM_MD_LEFT;
	if (b & RM_BTN_RIGHT) p |= RM_MD_RIGHT;
	if (b & RM_BTN_Y) p |= RM_MD_A;  // A, B, C: the bits rm_controls gives them
	if (b & RM_BTN_B) p |= RM_MD_B;
	if (b & RM_BTN_A) p |= RM_MD_C;
	if (b & RM_BTN_START) p |= RM_MD_START;
	rm_md_set_pad(p);
}

const rm_machine_t MD_M = {
	"Genesis",
	320,
	224,
	RM_MD_FPS,
	rm_md_start,
	rm_md_stop,
	md_buttons,
	rm_md_run_frame,
	rm_md_frame,
	rm_md_audio,
	rm_md_has_battery,
	rm_md_save,
	rm_md_state_save,
	rm_md_state_load,
	rm_md_reset,
	rm_md_info,
	[](const char*) {},
	rm_md_frame_format,
	nullptr,  // start_file
	rm_md_skip_video,
};

// ---- Super Nintendo ----------------------------------------------------------------

void snes_buttons(uint32_t b) {
	uint32_t p = 0;
	if (b & RM_BTN_UP) p |= RM_SNES_UP;
	if (b & RM_BTN_DOWN) p |= RM_SNES_DOWN;
	if (b & RM_BTN_LEFT) p |= RM_SNES_LEFT;
	if (b & RM_BTN_RIGHT) p |= RM_SNES_RIGHT;
	if (b & RM_BTN_A) p |= RM_SNES_A;
	if (b & RM_BTN_B) p |= RM_SNES_B;
	if (b & RM_BTN_X) p |= RM_SNES_X;
	if (b & RM_BTN_Y) p |= RM_SNES_Y;
	if (b & RM_BTN_L) p |= RM_SNES_L;
	if (b & RM_BTN_R) p |= RM_SNES_R;
	if (b & RM_BTN_START) p |= RM_SNES_START;
	if (b & RM_BTN_SELECT) p |= RM_SNES_SELECT;
	rm_snes_set_pad(p);
}

const rm_machine_t SNES_M = {
	"Super Nintendo",
	256,
	224,
	RM_SNES_FPS,
	rm_snes_start,
	rm_snes_stop,
	snes_buttons,
	rm_snes_run_frame,
	rm_snes_frame,
	rm_snes_audio,
	rm_snes_has_battery,
	rm_snes_save,
	rm_snes_state_save,
	rm_snes_state_load,
	rm_snes_reset,
	rm_snes_info,
	[](const char*) { rm_snes_set_late(rm_settings_get("game.snes_late")); },
	rm_snes_frame_format,
	nullptr,  // start_file
	rm_snes_skip_video,
};

// ---- Atari 2600 -----------------------------------------------------------------------

void a2600_buttons(uint32_t b) {
	uint32_t p = 0;
	if (b & RM_BTN_UP) p |= RM_A2600_UP;
	if (b & RM_BTN_DOWN) p |= RM_A2600_DOWN;
	if (b & RM_BTN_LEFT) p |= RM_A2600_LEFT;
	if (b & RM_BTN_RIGHT) p |= RM_A2600_RIGHT;
	if (b & RM_BTN_A) p |= RM_A2600_FIRE;               // the joystick's one button
	if (b & RM_BTN_START) p |= RM_A2600_RESET;          // the console's GAME RESET
	if (b & RM_BTN_SELECT) p |= RM_A2600_SELECT;        // GAME SELECT
	if (b & RM_BTN_L) p |= RM_A2600_DIFF_L;
	if (b & RM_BTN_R) p |= RM_A2600_DIFF_R;
	rm_a2600_set_pad(p);
}

const rm_machine_t A2600_M = {
	"Atari 2600",
	160,
	192,
	RM_A2600_FPS,
	rm_a2600_start,
	rm_a2600_stop,
	a2600_buttons,
	rm_a2600_run_frame,
	rm_a2600_frame,
	rm_a2600_audio,
	rm_a2600_has_battery,
	rm_a2600_save,
	rm_a2600_state_save,
	rm_a2600_state_load,
	rm_a2600_reset,
	rm_a2600_info,
	[](const char*) {},
	rm_a2600_frame_format,
	nullptr,  // start_file
};

}  // namespace

const rm_machine_t* rm_machine_for(const char* id) {
	if (!id) return nullptr;
	if (!strcmp(id, "nes")) return &NES;
	if (!strcmp(id, "gb") || !strcmp(id, "gbc")) return &GB;
	if (!strcmp(id, "mastersystem")) return &SMS;
	if (!strcmp(id, "gamegear")) return &GG;
	if (!strcmp(id, "pcengine")) return &PCE_M;
	if (!strcmp(id, "megadrive")) return &MD_M;
	if (!strcmp(id, "snes")) return &SNES_M;
	if (!strcmp(id, "atari2600")) return &A2600_M;
	if (!strcmp(id, "gba")) return rm_gba_machine();
	if (!strcmp(id, "arcade")) return rm_arcade_machine();
	if (!strcmp(id, "zxspectrum")) return rm_zx_machine();
	if (!strcmp(id, "atarist")) return rm_st_machine();
	if (!strcmp(id, "amiga")) return rm_amiga_machine();
	return nullptr;
}
