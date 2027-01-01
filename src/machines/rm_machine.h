// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// One interface for every emulated system, so the game loop (on the board,
// in the launcher preview, in extras/tools/game_host) runs any of them the
// same way: start a ROM, feed buttons, run a frame, take the picture and the
// audio, save.
//
//   const rm_machine_t *m = rm_machine_for("gbc");
//   m->start(rom, size, 32000, "/sdcard/retro_metro/saves/gbc/Game.sav", err, sizeof err);
//   every 1/m->fps s: m->set_buttons(held); m->run_frame();
//                     draw m->frame() (m->w x m->h RGB565, or video_format()'s
//                     size if the machine has one) with rm_video_fit;
//                     play m->audio(buf, RM_MACHINE_AUDIO_MAX) samples
//   m->stop();   then free the ROM (the SNES core uses it in place)
//
// Buttons are one mask for every system (the launcher's bit order); each
// machine maps them to its own pad, one bit to one button. Which controller
// button presses which bit, per system and with the player's remaps, is
// src/input/rm_controls (the game loop applies it).

#ifndef RM_MACHINE_H
#define RM_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "video/rm_video_scale.h"

#ifdef __cplusplus
extern "C" {
#endif

// The same bits as LAUNCHER_* (src/launcher/launcher.h).
#define RM_BTN_UP (1u << 0)
#define RM_BTN_DOWN (1u << 1)
#define RM_BTN_LEFT (1u << 2)
#define RM_BTN_RIGHT (1u << 3)
#define RM_BTN_A (1u << 4)
#define RM_BTN_B (1u << 5)
#define RM_BTN_L (1u << 6)
#define RM_BTN_R (1u << 7)
#define RM_BTN_START (1u << 8)
#define RM_BTN_SELECT (1u << 9)
#define RM_BTN_X (1u << 10)
#define RM_BTN_Y (1u << 11)
#define RM_BTN_MENU (1u << 12)  // a controller's Home/Guide: the in-game menu (never reaches a core)

#define RM_MACHINE_AUDIO_MAX 2048  // samples a frame, enough for any system at 32 kHz

typedef struct {
	const char* name;          // "NES", "Game Boy"
	uint16_t w, h;             // frame size
	double fps;
	bool (*start)(uint8_t* rom, size_t size, uint32_t sample_rate, const char* save_path, char* err, size_t cap);
	void (*stop)(void);
	void (*set_buttons)(uint32_t rm_btn);
	void (*run_frame)(void);
	const uint16_t* (*frame)(void);
	uint32_t (*audio)(int16_t* out, uint32_t cap);
	bool (*has_battery)(void);
	bool (*save)(void);
	bool (*state_save)(const char* path);
	bool (*state_load)(const char* path);
	void (*reset)(void);
	const char* (*info)(void);  // a line for logs: "mapper MMC1", "Game Boy Color mode"
  // Applies this system's settings that the core itself uses (the Game Boy
  // palette), from rm_settings_get_for(key, system_id). Call after start()
  // and whenever settings may have changed (leaving the in-game menu).
	void (*configure)(const char* system_id);
	// For cores whose picture changes size (the PC Engine): this frame's size
	// and shape, to scale with; frame() is then video_format()->w wide. NULL:
	// always w x h, shown as rm_video_system_format(system_id) says.
	const rm_video_format_t* (*video_format)(void);
	// For systems whose game is several files (arcade: a MAME ROM set in a
	// zip): starts from the game file's path instead of one loaded ROM, and
	// start() is not used. NULL: the game loop loads the ROM (rm_rom_load).
	bool (*start_file)(const char* path, uint32_t sample_rate, const char* save_path, char* err, size_t cap);
	// For cores slower than real time: true, and the next run_frame() needn't
	// draw its picture (it won't be shown; frame() keeps the last one). The
	// game loop asks this of every frame but the last when it's catching up.
	// NULL: always drawn.
	void (*skip_video)(bool skip);
	// Why the last state_load() failed, if the core knows ("saved with the
	// original BIOS..."), else NULL. NULL: never known.
	const char* (*state_load_error)(void);
	// For a machine that is a computer to write programs on: keeps what is in
	// its memory as a file it can start, with this extension (".z80"). NULL:
	// it isn't one.
	bool (*program_save)(const char* path);
	const char* program_ext;
	// For a large black and white picture (the monochrome Atari ST): the frame
	// as 16 pixels a word, the leftmost in bit 15, 1 is white, or NULL if it has
	// colors now. As RGB565 it is 16 times as large, too much to be moved for
	// each frame, so frame() only makes that when it is called. NULL: never.
	const uint16_t* (*frame_1bit)(void);
	// Whether this is a good moment for the save every few seconds of play, which
	// is put off until it is. NULL: always.
	bool (*may_save)(void);
	// For large pictures, which take long to copy: draws the next one, and every
	// one after it, in this buffer, which frame() returns from now on. The last
	// picture's buffer is the caller's until stop(), or until it gives it back
	// here; stop() frees the one the machine made, wherever that is by then. The
	// buffer has room for the machine's largest picture, and anything in it: each
	// picture is drawn whole. NULL: the machine keeps to its own.
	void (*draw_to)(uint16_t* buffer);
} rm_machine_t;

// The machine for a Retro_Metro system id ("nes", "gb", "gbc", "mastersystem",
// "gamegear", "pcengine", "megadrive", "snes", "atari2600", "arcade",
// "zxspectrum", "atarist", "amiga"), or NULL if that system has no core yet.
const rm_machine_t* rm_machine_for(const char* system_id);

#ifdef __cplusplus
}
#endif

#endif  // RM_MACHINE_H
