// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// The Retro_Metro launcher: an EmulationStation-style front end on LVGL.
//
//   systems view   a carousel of the systems that have games
//   games view     the game list on the left, art and details on the right;
//                  subfolders open in place, B goes back up
//   main menu      START, from either view: game, controller, interface,
//                  sound, network, scraper, update and system settings, quit
//                  (src/settings holds the values)
//
// It draws a 1280x720 landscape screen on whatever LVGL display is the
// default, reads the catalog (src/catalog, scanned beforehand), and takes
// input as a bitmask of held buttons, polled every frame. So the same code
// runs on the board (USB gamepads and GPIO buttons) and on a computer
// (extras/tools/launcher_host, keyboard in an SDL window).
//
// Compiled only when LVGL is available: other sketches in this library
// don't need LVGL installed.

#ifndef RM_LAUNCHER_H
#define RM_LAUNCHER_H

#include <stddef.h>
#include <stdint.h>

#include "catalog/rm_catalog.h"

#define LAUNCHER_WIDTH 1280
#define LAUNCHER_HEIGHT 720

// Buttons, by position (SNES layout): A = right face button, B = bottom.
enum {
	LAUNCHER_UP = 1u << 0,
	LAUNCHER_DOWN = 1u << 1,
	LAUNCHER_LEFT = 1u << 2,
	LAUNCHER_RIGHT = 1u << 3,
	LAUNCHER_A = 1u << 4,       // open / play
	LAUNCHER_B = 1u << 5,       // back
	LAUNCHER_L = 1u << 6,       // page up
	LAUNCHER_R = 1u << 7,       // page down
	LAUNCHER_START = 1u << 8,   // main menu
	LAUNCHER_SELECT = 1u << 9,
	LAUNCHER_X = 1u << 10,      // games only (SNES)
	LAUNCHER_Y = 1u << 11,
	LAUNCHER_HOME = 1u << 12,   // a controller's Home/Guide: back to the systems view
};

// What the launcher needs from the board (or the computer preview). Any
// callback may be NULL.
typedef struct {
	// The player picked a game. The launcher stays on screen; call
	// launcher_message() to report, or hide LVGL and run the emulator.
	void (*play)(const rm_system_t* sys, const rm_entry_t* game, void* ctx);
	// A menu action ("restart", "rescan", ...). Return
	// false if this device can't do it; the launcher then explains why.
	// Runs after input handling, so it may call launcher_reload().
	bool (*action)(const char* id, void* ctx);
	// Text for an info row ("pad.1", "net.ip", "storage", "version", ...).
	// Return false to show "-".
	bool (*info)(const char* id, char* out, size_t cap, void* ctx);
	// A setting changed in the menu (already stored; the launcher saves the
	// file shortly after). For hardware ones: volume, brightness.
	void (*setting_changed)(const char* key, int value, void* ctx);
	void* ctx;
} launcher_platform_t;

// Draw a theme's parallax panorama as one flattened, pre-scaled picture
// (launcher_art: art_flat_panorama) instead of scaling and blending its
// layers every frame: no parallax depth, much faster. For boards; call
// before launcher_splash(). Off by default.
void launcher_set_flat_panorama(bool on);
// Off: JPEG pictures that weren't converted into the art cache (a theme's
// backgrounds) are left out. The board's software decoder takes ~270 ms on
// a 1280x720 one, fails on progressive ones, and LVGL retries a failed
// picture on every frame: Carbon's ran the launcher at 0.4 fps. On by default.
void launcher_set_jpeg(bool on);
// The splash's sound plays this long after its first frame is drawn. 0 by
// default; set before launcher_splash().
void launcher_set_splash_sound_delay(uint32_t ms);
// A setting this device can't use right now: its row shows grayed out, with
// `why` in place of its value, and can't be changed. NULL `why` makes it usable again.
void launcher_set_unavailable(const char* setting_id, const char* why);
// While a game runs: the flat panorama's block, lent to the game (NULL and
// *size 0 if there's none); launcher_restore_memory() reads the pictures
// back into it from the card once the game has let it go.
void* launcher_release_memory(size_t* size);
void launcher_restore_memory(void);

// Builds the screen. `art_prefix` turns a card path into an LVGL image
// source, e.g. "A:" for the stdio file driver ("A:/sdcard/roms/...").
// Load settings (rm_settings_load) first. `platform` is copied.
void launcher_create(const char* art_prefix, const launcher_platform_t* platform);

// Startup splash, before the (slow) catalog scan: the selected theme's
// splash (splash/frame_<n>.png or splash.png) or a built-in one. Load themes
// and settings first; keep running lv_timer_handler() while scanning;
// launcher_create() replaces it. A status line shows `text`.
void launcher_splash(const char* art_prefix);
void launcher_splash_status(const char* text);
bool launcher_splash_ready(void);  // the theme's minimum splash time has passed

// Box art cache (launcher_art.h): after the catalog scan, while the splash
// shows. begin() points the launcher at <card_root>/retro_metro/cache/art and
// lists the pictures; each step() converts one that isn't cached yet (status
// on the splash) and returns true while there's more. The launcher shows
// cached pictures from then on; uncached ones still show, slower.
void launcher_art_begin(const char* card_root);
bool launcher_art_step(void);
size_t launcher_art_built(void);  // pictures converted by the steps so far

// A bezel picture (src/video/rm_bezel picks it) as the screen shows it:
// converted once into the art cache (1280x720 RGB565, flattened over
// black; slow the first time), then read. A malloc'd LAUNCHER_WIDTH x
// LAUNCHER_HEIGHT picture to free(), or NULL if it can't be decoded.
uint16_t* launcher_bezel_load(const char* png);
// The same into the caller's LAUNCHER_WIDTH x LAUNCHER_HEIGHT buffer (the
// board keeps one for every game, so PSRAM doesn't fragment). 1: loaded;
// 0: not prepared, and couldn't be converted here (the board hasn't the
// memory: launcher_host <card> --prepare on a computer); -1: couldn't read.
int launcher_bezel_load_into(const char* png, uint16_t* dst);
// The prepared file that bezel is (or would be) read from, for messages.
void launcher_bezel_cache_file(const char* png, char* out, size_t cap);

// In-game menu, over the paused game (on LVGL's top layer): Resume, Save
// state, Load state, State slot, Reset, this system's video settings, Quit.
// Save/Load/Reset/Quit arrive through platform.action as "game.save",
// "game.load", "game.reset", "game.quit" (the slot is the "game.slot"
// setting; slot info comes from platform.info "game.slot.info"). For a program
// on an emulated computer also "game.program:<name>", if platform.info
// "game.program" gives its name; "game.program.exists:<name>" is asked first. B, START or
// SELECT close it; the platform resumes when launcher_game_menu_is_open()
// turns false. `title` is the game's name.
void launcher_game_menu(const char* title);
bool launcher_game_menu_is_open(void);
void launcher_game_menu_close(void);

// Rebuild everything after the catalog changed (rm_catalog_scan again).
void launcher_reload(void);
// Before a rescan: notes where the player is (by system and file, which
// survive it), and shows a "looking for games" box. launcher_reload()
// afterwards puts them back there and closes the box.
void launcher_rescan_prepare(void);

// Files were added to one system's folder: scans it again (`note`: what the
// box says meanwhile) and shows the lists, the player where they were.
void launcher_system_changed(const char* id, const char* note);

// The launcher's text field (a password, a program's name) is open: a USB
// keyboard then types into it with launcher_type(): ASCII, '\n' is Done,
// '\b' deletes, 0x1b cancels.
bool launcher_keyboard_open(void);
void launcher_type(char c);

// Feed the buttons held right now, every frame. Handles edges and repeat
// (hold a direction to scroll; it speeds up). Home closes any menu or box
// and goes back to the systems view; in the in-game menu it resumes the game.
void launcher_input(uint32_t held, uint32_t now_ms);

// A modal box over the launcher; A or B closes it.
void launcher_message(const char* title, const char* body);

#endif  // RM_LAUNCHER_H
