// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Retro_Metro settings: a fixed table of named values with defaults, kept in
// /retro_metro/settings.json on the SD card (extras/SD_CARD_LAYOUT.md), those of the
// board in its flash (rm_settings_set_store).
//
// Every setting is an int underneath:
//   BOOL    0/1, saved as true/false
//   CHOICE  index into its choices, saved as the choice's text, so the
//           file stays readable and survives reordering
//   RANGE   min..max in steps, saved as a number
//
// The file is a flat JSON object. Unknown keys and bad values are ignored
// (the default stays), so a hand-edited or older file never breaks startup.
// Board-agnostic (stdio only).

#ifndef RM_SETTINGS_H
#define RM_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RM_SET_BOOL, RM_SET_CHOICE, RM_SET_RANGE } rm_setting_type_t;

typedef struct {
	const char* key;               // "sound.volume"
	rm_setting_type_t type;
	int def;
	int min, max, step;            // RANGE
	const char* const* choices;    // CHOICE: NULL-terminated (see rm_settings_set_choices)
	const char* unit;              // RANGE: shown after the number ("%"), may be NULL
} rm_setting_def_t;

extern const rm_setting_def_t RM_SETTINGS[];
extern const size_t RM_SETTING_COUNT;

const rm_setting_def_t* rm_settings_def(const char* key);  // NULL if unknown

int rm_settings_get(const char* key);       // default if never set; 0 if unknown
bool rm_settings_set(const char* key, int value);  // clamps/validates; true if it changed
int rm_settings_step(const char* key, int dir, bool wrap);  // +1/-1: toggle, next choice, +/- step
void rm_settings_format(const char* key, char* out, size_t cap);  // "On", "5 min", "70%"
void rm_settings_reset(void);

// Replace a CHOICE setting's list at runtime (e.g. "ui.theme" with the
// themes found on the card). Call before rm_settings_load() so saved names
// resolve; `choices` (NULL-terminated) must stay valid.
void rm_settings_set_choices(const char* key, const char* const* choices);
const char* const* rm_settings_choices(const char* key);  // the list in use; NULL if not a CHOICE

// Per-system overrides of the video settings (game.aspect, game.overscan,
// game.gb_palette, game.arcade_rotation), saved as "game.aspect@nes": "Pixel perfect".
bool rm_settings_overridable(const char* key);
int rm_settings_override(const char* key, const char* system);      // -1: none (Default)
int rm_settings_get_for(const char* key, const char* system);       // override, else global
bool rm_settings_set_override(const char* key, const char* system, int value);  // -1 clears; true if changed
int rm_settings_step_override(const char* key, const char* system, int dir, bool wrap);  // Default -> values

// Text values under "map." keys: the controller remaps (src/input/
// rm_controls), saved as "map.snes.b": "Y". Cleared by rm_settings_reset().
const char* rm_settings_get_text(const char* key);                // NULL if unset
bool rm_settings_set_text(const char* key, const char* value);    // NULL removes; true if changed
// Changes whenever a text value may have (set, reset, load): a cue to
// re-read them.
unsigned rm_settings_text_generation(void);

// Settings that fit the board and not the card, such as its volume and whether Wi-Fi is
// on, can be kept elsewhere: give these before rm_settings_load(). They then count,
// and not what the file says, which no longer has them. read: free() its result; NULL
// if there is nothing yet, and then the file's are taken over.
void rm_settings_set_store(char* (*read)(void), bool (*write)(const char* text));

// `path` is remembered for rm_settings_save(). Missing file = all defaults
// (returns false). Save creates the folder if needed.
bool rm_settings_load(const char* path);
bool rm_settings_save(void);
const char* rm_settings_path(void);

#ifdef __cplusplus
}
#endif

#endif  // RM_SETTINGS_H
