// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Playing a game: the part the board's sketch and the computer preview
// share. It starts a system's core (src/machines/rm_machine.h) on a ROM,
// runs frames at the system's own rate, turns the hotkey into "open the
// in-game menu", carries out the menu's actions (save/load state, reset,
// quit), keeps the battery save written, and tells the platform what to
// show and play.
//
// The platform supplies a clock, a way to show a frame and a way to play
// audio (rm_game_platform_t), and draws the menu itself (the launcher's
// launcher_game_menu()). Board-agnostic.
//
//   rm_game_start(&platform, "nes", rom_path, saves_stem, title, err, sizeof err);
//   every input tick:
//     switch (rm_game_tick(buttons_held)) {
//       case RM_GAME_MENU: open the in-game menu; rm_game_pause(); break;
//       ...
//     }
//   menu closed: rm_game_resume();
//   menu action "game.save" etc.: rm_game_action(id, note, sizeof note);
//   quit: rm_game_stop();
//
// Buttons are the launcher's / rm_machine's bit mask (RM_BTN_*).

#ifndef RM_GAME_H
#define RM_GAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "machines/rm_machine.h"
#include "video/rm_video_scale.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RM_GAME_SAMPLE_RATE 32000
#define RM_GAME_BATTERY_SAVE_MS 5000  // write a changed battery save this often (of game time)
#define RM_GAME_HOLD_SELECT_MS 800    // "Hold Select" hotkey

typedef struct {
	uint32_t (*now_ms)(void* ctx);
	// The latest frame: `frame` is fmt->w x fmt->h RGB565 (pitch fmt->w);
	// `rect` says which part goes where on the RM_SCREEN_W x RM_SCREEN_H
	// screen. `refit` is true when the rect changed (new game, settings, or the
	// core switched video mode): clear the borders.
	void (*present)(const uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* rect, bool refit,
	                void* ctx);
	// A frame's audio, mono at RM_GAME_SAMPLE_RATE (on the board and in the
	// preview: into src/audio/rm_audio_ring).
	void (*audio)(const int16_t* samples, uint32_t count, void* ctx);
	// The game paused or quit: go silent (rm_audio_ring_pause()).
	void (*audio_pause)(void* ctx);
	// The game started or resumed: start afresh (rm_audio_ring_restart(), and
	// the volume setting).
	void (*audio_resume)(void* ctx);
	void* ctx;
	// Optional: like present(), for a machine's frame_1bit(). False if it can't
	// show it (the size, no memory): the same frame then comes to present().
	bool (*present_1bit)(const uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* rect, bool refit,
	                     void* ctx);
	// Optional: like present(), for a machine with draw_to(), without a copy: the
	// platform keeps `frame` and returns another buffer for the next picture. What
	// is in `frame` stays as it is until that buffer comes back from here. NULL if
	// it can't: the same frame then comes to present().
	uint16_t* (*present_swap)(uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* rect, bool refit,
	                          void* ctx);
} rm_game_platform_t;

typedef enum {
	RM_GAME_IDLE,     // no game, or paused
	RM_GAME_RUNNING,  // frames ran (or none were due yet)
	RM_GAME_MENU,     // the hotkey: the platform opens the in-game menu and calls rm_game_pause()
} rm_game_event_t;

typedef enum {
	RM_GAME_ACTION_UNKNOWN,   // not a game action
	RM_GAME_ACTION_DONE,      // done; `note` says what ("Saved to slot 2"); close the menu
	RM_GAME_ACTION_DECLINED,  // can't (Load with an empty slot); the menu explains
	RM_GAME_ACTION_QUIT,      // close the menu and call rm_game_stop()
} rm_game_action_t;

// Loads the ROM and starts `system_id`'s core. `saves_stem` is the save
// files' path without extension (<card>/retro_metro/saves/<system>/<rom>):
// the battery save is <stem>.sav, states <stem>.state<N>, the exit state
// <stem>.auto. False, with a message in `err`, if it can't start.
bool rm_game_start(const rm_game_platform_t* platform, const char* system_id, const char* rom_path,
                   const char* saves_stem, const char* title, char* err, size_t err_cap);
void rm_game_stop(void);  // the exit state (if "Save state on exit"), battery save, frees the ROM
bool rm_game_active(void);
bool rm_game_paused(void);

// Every input tick (each display refresh or faster): runs the frames due by
// now at the system's frame rate with these buttons held, then presents the
// last one. Watches for the hotkey.
rm_game_event_t rm_game_tick(uint32_t held);

void rm_game_pause(void);   // the in-game menu is up: no frames, audio flushed
void rm_game_resume(void);  // menu closed: settings re-applied, pacing restarts from the paused frame,
							// and the buttons still held don't reach the game until released

// The in-game menu's actions: "game.save", "game.load", "game.reset",
// "game.quit" (src/launcher, M_INGAME). Uses the "game.slot" setting.
rm_game_action_t rm_game_action(const char* id, char* note, size_t note_cap);
// "In this slot": "Empty" or "Saved Nov 17  14:47".
void rm_game_slot_info(char* out, size_t cap);

// Where on the screen the game is fitted: the whole screen (the default),
// or a bezel's window (src/video/rm_bezel). Takes effect at the next fit:
// call it before rm_game_start(), or before rm_game_resume().
void rm_game_set_viewport(uint16_t x, uint16_t y, uint16_t w, uint16_t h);

const char* rm_game_title(void);
const char* rm_game_system(void);
const rm_machine_t* rm_game_machine(void);
uint64_t rm_game_frames(void);  // frames run since start

// True when the next frame is already due: the game is running late.
bool rm_game_behind(void);

// Frame-pacing diagnostics since the last call (both reset on read): frames
// emulated beyond the one due per tick (catch-up), and frames jumped over by
// the skip-ahead branch after falling too far behind.
void rm_game_frame_stats(uint64_t* catchup, uint64_t* skipped);

// Programs the player writes on an emulated computer (RM_BASIC_EXT and
// RM_PROGRAMS_FOLDER in rm_systems.h). rm_game_action("game.program:<name>")
// keeps the running one under that name. False: this game isn't such a
// program. `out` gets the name it has, "" if none yet.
bool rm_game_program_name(char* out, size_t cap);
bool rm_game_program_exists(const char* name);
// Whether one was kept since the last call: the catalog doesn't have it yet.
bool rm_game_take_program_saved(void);

#ifdef __cplusplus
}
#endif

#endif  // RM_GAME_H
