// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// rm_game on a thread of its own (on the board: a task on core 1), with the
// launcher's UI on another.
//
// rm_game is single-threaded, so it is never shared: it is HANDED between
// the two threads. One atomic state says who owns it:
//
//   UI       no game, or a game the UI holds: starting it (rm_game_start),
//            the in-game menu (rm_game_action, rm_game_slot_info, ...),
//            stopping it (rm_game_stop)
//   RUN      the game thread: rm_game_tick() with the latest buttons
//   MENU     the game thread saw the hotkey, paused the game and gave it
//            back; the UI takes it with rm_game_runner_take_menu()
//   RESUME   the UI closed the menu; the game thread resumes the game
//            (rm_game_resume) and goes on to RUN
//
// Each hand-over is a release store matched by an acquire load, so whatever
// one thread did to the game is visible to the other when it takes over.
// The game thread is also the audio ring's producer while it owns the game
// (rm_game's audio, audio_pause and audio_resume hooks run on it).
//
// UI thread:
//   rm_game_start(...);  rm_game_runner_begin();     // the game thread takes over
//   every frame:  rm_game_runner_set_input(held);
//                 if (rm_game_runner_take_menu()) open the in-game menu;
//   menu closed:  rm_game_runner_resume();
//   menu's Quit:  rm_game_stop();  rm_game_runner_end();
//
// Game thread, forever:
//   if (!rm_game_runner_step()) sleep a little (nothing to run);
//
// The platform's present hook runs on the game thread. Board-agnostic.

#ifndef RM_GAME_RUNNER_H
#define RM_GAME_RUNNER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	RM_RUNNER_UI,
	RM_RUNNER_RUN,
	RM_RUNNER_MENU,
	RM_RUNNER_RESUME,
} rm_runner_state_t;

// ---- UI thread ----
// Hands a started game (rm_game_start) to the game thread.
void rm_game_runner_begin(void);
// The buttons held now (RM_BTN_*), for the game thread's next tick.
void rm_game_runner_set_input(uint32_t held);
// True once when the game thread has paused the game for the hotkey: the UI
// owns it now and opens the in-game menu.
bool rm_game_runner_take_menu(void);
// The in-game menu closed: the game thread resumes the game.
void rm_game_runner_resume(void);
// After rm_game_stop(): no game.
void rm_game_runner_end(void);
// True while the game thread owns the game (RUN, MENU not yet taken, RESUME):
// the UI must not touch rm_game, and shows the game, not the launcher.
bool rm_game_runner_playing(void);

// ---- Game thread ----
// One input tick if the game thread owns the game. False when there was
// nothing to do (the UI owns it): sleep before the next call.
bool rm_game_runner_step(void);
// True when the game runs and its next frame is already due: don't sleep long
// before the next step. The UI thread still needs a turn, to read the buttons.
bool rm_game_runner_behind(void);

// ---- Either ----
rm_runner_state_t rm_game_runner_state(void);

#ifdef __cplusplus
}
#endif

#endif  // RM_GAME_RUNNER_H
