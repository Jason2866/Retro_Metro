// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "settings/rm_settings.h"
#include "settings/rm_time.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <map>
#include <string>
#include <vector>

namespace {

const char* const ASPECT[] = {"Original", "Pixel perfect", "Stretch", nullptr};
const char* const LAYOUT[] = {"Nintendo (A right)", "Xbox (A bottom)", nullptr};
// A USB keyboard's layout (src/input/rm_keyboard.h).
const char* const KEYBOARD[] = {"American", "German", "German (Apple)", nullptr};
const char* const MOUSE[] = {"Slow", "Normal", "Fast", nullptr};
// The in-game menu: both buttons together, or a long press of Select (a tap
// still reaches the game).
const char* const HOTKEY[] = {"Select + Start", "Hold Select", nullptr};
const char* const THEMES_BUILTIN[] = {"Retro Metro", nullptr};  // + /themes, at runtime
const char* const SAVER[] = {"Off", "1 min", "5 min", "10 min", nullptr};
const char* const SAVER_STYLE[] = {"Slideshow", "Dim", "Black", nullptr};
// Colors for original Game Boy games (src/machines/gb/rm_gb.cpp maps these,
// in this order, to gnuboy's palettes). "Game Boy Color" is what a real GBC
// does: a palette chosen by title for Nintendo carts, dark green otherwise.
// The GBC-named ones are the GBC's own palettes, picked there with a button
// combo at power-on.
const char* const GB_PALETTE[] = {
	"Game Boy Color", "Original green", "Pocket",     "Grayscale", "Brown",     "Dark brown", "Red",      "Orange",
	"Yellow",         "Green",          "Dark green", "Blue",      "Dark blue", "Pastel",     "Inverted", nullptr};
// How arcade games are drawn (src/machines/arcade), as Batocera names it:
// the picture turned clockwise by this much. 0 is upright (yoko) on the
// landscape screen; 90 and 270 are on its side (tate) for a display turned
// on its side (270: top on the left, turn the display clockwise to play);
// 180 is upside down (a cocktail table).
const char* const ARCADE_ROTATION[] = {"0 Degrees", "90 Degrees", "180 Degrees", "270 Degrees", nullptr};
// Bezel sets in <card>/bezels (src/video/rm_bezel), replaced at runtime.
const char* const BEZELS_BUILTIN[] = {"Off", nullptr};
// The Atari ST's TOS versions on the card, replaced when a game starts (src/machines/st).
const char* const ST_TOS[] = {"None", nullptr};
const char* const ST_MODEL[] = {"ST", "STE", nullptr};
const char* const ST_CONTROLLER[] = {"Mouse, joystick", "Pinball keys", nullptr};
const char* const AMIGA_CONTROLLER[] = {"Joystick, mouse", "Pinball keys", nullptr};
// Its Kickstart versions on the card, replaced when a game starts (src/machines/amiga).
const char* const AMIGA_KICKSTART[] = {"None", nullptr};
const char* const AMIGA_FAST_RAM[] = {"Off", "4 MB", nullptr};
const char* const AMIGA_HARD_DISK[] = {"Off", "On", "Start from it", nullptr};
const char* const ST_MONITOR[] = {"Color", "Monochrome", nullptr};
const char* const ST_DRIVE_B[] = {"Game's disk", "My disk 1", "My disk 2", "My disk 3", "My disk 4", "My disk 5",
                                  "My disk 6",   "My disk 7", "My disk 8", "My disk 9", nullptr};
const char* const SCRAPE_SHOT[] = {"In-game", "Title screen", nullptr};
const char* const CLOCK[] = {"Off", "12-hour", "24-hour", nullptr};
const char* const SORT[] = {"Name, A-Z", "Name, Z-A", "Release year", "Rating", "Developer", nullptr};

}  // namespace

const rm_setting_def_t RM_SETTINGS[] = {
	// Game settings
	{"game.aspect", RM_SET_CHOICE, 0, 0, 0, 0, ASPECT, nullptr},
	{"game.overscan", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},
	{"game.gb_palette", RM_SET_CHOICE, 0, 0, 0, 0, GB_PALETTE, nullptr},
	{"game.arcade_rotation", RM_SET_CHOICE, 0, 0, 0, 0, ARCADE_ROTATION, nullptr},
	{"game.snes_late", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},  // faster, a frame's delay (src/machines/snes)
	{"game.gba_bios", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},  // the BIOS file on the card, if there is one
	{"game.bezel", RM_SET_CHOICE, 0, 0, 0, 0, BEZELS_BUILTIN, nullptr},
	{"game.st_tos", RM_SET_CHOICE, 0, 0, 0, 0, ST_TOS, nullptr},  // the running game's; it is kept beside its saves
	{"game.st_model", RM_SET_CHOICE, 0, 0, 0, 0, ST_MODEL, nullptr},  // the same
	{"game.st_controller", RM_SET_CHOICE, 0, 0, 0, 0, ST_CONTROLLER, nullptr},  // the same
	{"game.st_monitor", RM_SET_CHOICE, 0, 0, 0, 0, ST_MONITOR, nullptr},  // the same
	{"game.st_drive_b", RM_SET_CHOICE, 0, 0, 0, 0, ST_DRIVE_B, nullptr},  // the same
	{"game.st_hard_disk", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},  // the same
	{"game.amiga_controller", RM_SET_CHOICE, 0, 0, 0, 0, AMIGA_CONTROLLER, nullptr},  // the same
	{"game.amiga_save_disk", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},  // the same
	{"game.amiga_drive_2", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},  // the same
	{"game.amiga_hard_disk", RM_SET_CHOICE, 0, 0, 0, 0, AMIGA_HARD_DISK, nullptr},  // the same
	{"game.amiga_fast_ram", RM_SET_CHOICE, 0, 0, 0, 0, AMIGA_FAST_RAM, nullptr},  // the same
	{"game.amiga_kickstart", RM_SET_CHOICE, 0, 0, 0, 0, AMIGA_KICKSTART, nullptr},  // the same
	{"game.slot", RM_SET_RANGE, 1, 1, 4, 1, nullptr,
	 nullptr},     // save-state slot  // crop overscan (NES: 8 lines top and bottom)
	{"game.show_fps", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},
	{"game.autosave", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},
	{"game.autoload", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},
	// Controllers
	{"input.touch", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},
	{"input.bluetooth", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},
	{"input.layout", RM_SET_CHOICE, 0, 0, 0, 0, LAYOUT, nullptr},
	{"input.hotkey", RM_SET_CHOICE, 0, 0, 0, 0, HOTKEY, nullptr},
	{"input.keyboard", RM_SET_CHOICE, 0, 0, 0, 0, KEYBOARD, nullptr},
	{"input.mouse", RM_SET_CHOICE, 1, 0, 0, 0, MOUSE, nullptr},  // how fast it is, in the Atari ST and the Amiga
	// User interface
	{"ui.theme", RM_SET_CHOICE, 0, 0, 0, 0, THEMES_BUILTIN, nullptr},
	{"ui.screensaver", RM_SET_CHOICE, 2, 0, 0, 0, SAVER, nullptr},
	{"ui.saver_style", RM_SET_CHOICE, 0, 0, 0, 0, SAVER_STYLE, nullptr},
	{"ui.hints", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},
	{"ui.card_art", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},
	{"ui.clock", RM_SET_CHOICE, 1, 0, 0, 0, CLOCK, nullptr},
	// Game list view (SELECT in a game list)
	{"view.sort", RM_SET_CHOICE, 0, 0, 0, 0, SORT, nullptr},
	{"view.favorites", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},
	{"view.folders", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},
	// Sound
	{"sound.volume", RM_SET_RANGE, 70, 0, 100, 5, nullptr, "%"},
	{"sound.ui", RM_SET_BOOL, 1, 0, 1, 1, nullptr, nullptr},
	// Network
	{"net.wifi", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},
	{"net.web", RM_SET_BOOL, 0, 0, 1, 1, nullptr, nullptr},
	{"scrape.shot", RM_SET_CHOICE, 0, 0, 0, 0, SCRAPE_SHOT, nullptr},
	// System
	{"system.brightness", RM_SET_RANGE, 100, 10, 100, 10, nullptr, "%"},
	{"system.timezone", RM_SET_CHOICE, 0, 0, 0, 0, RM_TIME_ZONES, nullptr},
};
const size_t RM_SETTING_COUNT = sizeof(RM_SETTINGS) / sizeof(RM_SETTINGS[0]);

namespace {

int g_value[sizeof(RM_SETTINGS) / sizeof(RM_SETTINGS[0])];
const char* const* g_choices[sizeof(RM_SETTINGS) / sizeof(RM_SETTINGS[0])];  // runtime overrides
bool g_init;
std::string g_path;
// Per-system overrides: "game.aspect@nes" -> value. Absent = follow the global.
std::map<std::string, int> g_override;
// Text values ("map.snes.b" -> "Y").
std::map<std::string, std::string> g_text;
unsigned g_text_gen;

bool text_key(const std::string& k) {
	return k.compare(0, 4, "map.") == 0 && k.size() > 4 && k.size() < 64;
}

bool overridable(const char* key) {
	return !strcmp(key, "game.aspect") || !strcmp(key, "game.overscan") || !strcmp(key, "game.gb_palette") ||
	       !strcmp(key, "game.arcade_rotation");
}

char* (*g_store_read)(void);
bool (*g_store_write)(const char*);
std::string g_stored;  // what it has

// What is plugged into the board or stands around it. The rest is about the games and
// themes on the card.
bool of_board(const char* key) {
	static const char* const KEYS[] = {
		"input.touch", "input.bluetooth", "input.keyboard", "input.mouse",       "sound.volume",
		"net.wifi",    "net.web",         "system.brightness", "system.timezone",
	};
	for (const char* k : KEYS)
		if (!strcmp(k, key)) return true;
	return false;
}

// Parse a saved value for `d` (as written by save); false if it doesn't fit.
bool parse_value(const rm_setting_def_t& d, const std::string& val, int* out);

int index_of(const char* key) {
	for (size_t i = 0; i < RM_SETTING_COUNT; i++)
		if (!strcmp(RM_SETTINGS[i].key, key)) return (int)i;
	return -1;
}

const char* const* choices_of(const rm_setting_def_t& d) {
	size_t i = (size_t)(&d - RM_SETTINGS);
	return g_choices[i] ? g_choices[i] : d.choices;
}

int choice_count(const rm_setting_def_t& d) {
	const char* const* c = choices_of(d);
	int n = 0;
	while (c[n]) n++;
	return n;
}

void ensure_init() {
	if (g_init) return;
	rm_settings_reset();
}

bool valid(const rm_setting_def_t& d, int v) {
	switch (d.type) {
		case RM_SET_BOOL: return v == 0 || v == 1;
		case RM_SET_CHOICE: return v >= 0 && v < choice_count(d);
		case RM_SET_RANGE: return v >= d.min && v <= d.max;
	}
	return false;
}

}  // namespace

const rm_setting_def_t* rm_settings_def(const char* key) {
	int i = index_of(key);
	return i < 0 ? nullptr : &RM_SETTINGS[i];
}

void rm_settings_reset(void) {
	for (size_t i = 0; i < RM_SETTING_COUNT; i++) g_value[i] = RM_SETTINGS[i].def;
	g_override.clear();
	g_text.clear();
	g_text_gen++;
	g_init = true;
}

bool rm_settings_overridable(const char* key) {
	return overridable(key);
}

const char* rm_settings_get_text(const char* key) {
	ensure_init();
	auto it = g_text.find(key ? key : "");
	return it == g_text.end() ? nullptr : it->second.c_str();
}

bool rm_settings_set_text(const char* key, const char* value) {
	ensure_init();
	if (!key || !text_key(key)) return false;
	auto it = g_text.find(key);
	if (!value) {
		if (it == g_text.end()) return false;
		g_text.erase(it);
	} else {
		if (strlen(value) > 32 || strchr(value, '"') || strchr(value, '\\')) return false;
		if (it != g_text.end() && it->second == value) return false;
		g_text[key] = value;
	}
	g_text_gen++;
	return true;
}

unsigned rm_settings_text_generation(void) {
	return g_text_gen;
}

int rm_settings_override(const char* key, const char* system) {
	ensure_init();
	auto it = g_override.find(std::string(key) + "@" + system);
	return it == g_override.end() ? -1 : it->second;
}

int rm_settings_get_for(const char* key, const char* system) {
	int v = system ? rm_settings_override(key, system) : -1;
	return v >= 0 ? v : rm_settings_get(key);
}

bool rm_settings_set_override(const char* key, const char* system, int value) {
	ensure_init();
	const rm_setting_def_t* d = rm_settings_def(key);
	if (!d || !overridable(key) || !system || !*system) return false;
	std::string k = std::string(key) + "@" + system;
	int before = g_override.count(k) ? g_override[k] : -1;
	if (value < 0) g_override.erase(k);
	else if (valid(*d, value)) g_override[k] = value;
	else return false;
	return before != (value < 0 ? -1 : value);
}

int rm_settings_step_override(const char* key, const char* system, int dir, bool wrap) {
	// Cycle: Default (-1), then each value. BOOL: Default, Off, On.
	const rm_setting_def_t* d = rm_settings_def(key);
	if (!d || !overridable(key)) return -1;
	int n = d->type == RM_SET_CHOICE ? choice_count(*d) : d->type == RM_SET_BOOL ? 2 : 0;
	if (!n) return -1;
	int v = rm_settings_override(key, system) + 1;  // 0 = Default, 1.. = values
	v += dir;
	if (v < 0) v = wrap ? n : 0;
	if (v > n) v = wrap ? 0 : n;
	rm_settings_set_override(key, system, v - 1);
	return v - 1;
}

int rm_settings_get(const char* key) {
	ensure_init();
	int i = index_of(key);
	return i < 0 ? 0 : g_value[i];
}

bool rm_settings_set(const char* key, int v) {
	ensure_init();
	int i = index_of(key);
	if (i < 0) return false;
	const rm_setting_def_t& d = RM_SETTINGS[i];
	if (d.type == RM_SET_RANGE) {
		if (v < d.min) v = d.min;
		if (v > d.max) v = d.max;
	}
	if (!valid(d, v) || g_value[i] == v) return false;
	g_value[i] = v;
	return true;
}

int rm_settings_step(const char* key, int dir, bool wrap) {
	ensure_init();
	int i = index_of(key);
	if (i < 0) return 0;
	const rm_setting_def_t& d = RM_SETTINGS[i];
	int v = g_value[i];
	switch (d.type) {
		case RM_SET_BOOL: v = !v; break;
		case RM_SET_CHOICE: {
			int n = choice_count(d);
			v += dir;
			if (v < 0) v = wrap ? n - 1 : 0;
			if (v >= n) v = wrap ? 0 : n - 1;
			break;
		}
		case RM_SET_RANGE: v += dir * d.step; break;
	}
	rm_settings_set(key, v);
	return g_value[i];
}

void rm_settings_format(const char* key, char* out, size_t cap) {
	const rm_setting_def_t* d = rm_settings_def(key);
	if (!d) {
		snprintf(out, cap, "?");
		return;
	}
	int v = rm_settings_get(key);
	switch (d->type) {
		case RM_SET_BOOL: snprintf(out, cap, "%s", v ? "On" : "Off"); break;
		case RM_SET_CHOICE: snprintf(out, cap, "%s", choices_of(*d)[v]); break;
		case RM_SET_RANGE: snprintf(out, cap, "%d%s", v, d->unit ? d->unit : ""); break;
	}
}

// ---- File ------------------------------------------------------------------

const char* rm_settings_path(void) {
	return g_path.c_str();
}

// The values as the file has them, each on its own line
static std::string setting_text(const rm_setting_def_t& d, int x) {
	if (d.type == RM_SET_BOOL) return x ? "true" : "false";
	if (d.type == RM_SET_CHOICE) return std::string("\"") + choices_of(d)[x] + "\"";
	return std::to_string(x);
}

static std::string json(const std::vector<std::string>& lines) {
	std::string s = "{\n";
	for (size_t i = 0; i < lines.size(); i++) s += "  " + lines[i] + (i + 1 < lines.size() ? ",\n" : "\n");
	return s + "}\n";
}

// The global settings: the board's own, or the others
static std::vector<std::string> setting_lines(bool board) {
	std::vector<std::string> lines;
	for (size_t i = 0; i < RM_SETTING_COUNT; i++)
		if (of_board(RM_SETTINGS[i].key) == board)
			lines.push_back("\"" + std::string(RM_SETTINGS[i].key) + "\": " + setting_text(RM_SETTINGS[i], g_value[i]));
	return lines;
}

static bool save_store() {
	const std::string text = json(setting_lines(true));
	if (text == g_stored) return true;  // the flash wears out
	if (!g_store_write(text.c_str())) return false;
	g_stored = text;
	return true;
}

void rm_settings_set_store(char* (*read)(void), bool (*write)(const char* text)) {
	g_store_read = read;
	g_store_write = write;
	g_stored.clear();
}

bool rm_settings_save(void) {
	ensure_init();
	if (g_path.empty()) return false;
	// Create the parent folder (one level: /retro_metro).
	size_t slash = g_path.rfind('/');
	if (slash != std::string::npos && slash > 0) mkdir(g_path.substr(0, slash).c_str(), 0755);
	const bool stored = g_store_write && save_store();
	std::string tmp = g_path + ".tmp";
	FILE* f = fopen(tmp.c_str(), "w");
	if (!f) return false;
	std::vector<std::string> lines = setting_lines(false);
	if (!stored)
		for (const std::string& l : setting_lines(true)) lines.push_back(l);
	// Per-system overrides, after the globals, then the remaps.
	for (auto& o : g_override)
		lines.push_back("\"" + o.first +
		                "\": " + setting_text(*rm_settings_def(o.first.substr(0, o.first.find('@')).c_str()), o.second));
	for (auto& t : g_text) lines.push_back("\"" + t.first + "\": \"" + t.second + "\"");
	bool ok = fputs(json(lines).c_str(), f) >= 0 && fflush(f) == 0;
	ok = (fclose(f) == 0) && ok;
	// Replace in one step, so a power cut mid-save leaves the old file. FAT's
	// rename won't overwrite, so remove first.
	if (ok) {
		remove(g_path.c_str());
		ok = rename(tmp.c_str(), g_path.c_str()) == 0;
	}
	return ok;
}

static void take_over(const std::string& s, bool board_only);

bool rm_settings_load(const char* path) {
	rm_settings_reset();
	g_path = path ? path : "";
	FILE* f = fopen(g_path.c_str(), "r");
	if (f) {
		std::string s;
		char buf[512];
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && s.size() < 64 * 1024) s.append(buf, n);
		fclose(f);
		take_over(s, false);
	}
	if (g_store_read) {
		if (char* const text = g_store_read()) {
			g_stored = text;
			free(text);
			take_over(g_stored, true);
		} else if (g_store_write) {
			save_store();
		}
	}
	return f != nullptr;
}

static void take_over(const std::string& s, bool board_only) {
	// Tolerant scan for "key": value pairs.
	size_t p = 0;
	while ((p = s.find('"', p)) != std::string::npos) {
		size_t q = s.find('"', p + 1);
		if (q == std::string::npos) break;
		std::string key = s.substr(p + 1, q - p - 1);
		size_t c = q + 1;
		while (c < s.size() && isspace((unsigned char)s[c])) c++;
		if (c >= s.size() || s[c] != ':') {
			p = q + 1;
			continue;
		}
		c++;
		while (c < s.size() && isspace((unsigned char)s[c])) c++;
		std::string val;
		size_t end;
		if (c < s.size() && s[c] == '"') {
			end = s.find('"', c + 1);
			if (end == std::string::npos) break;
			val = s.substr(c + 1, end - c - 1);
			end++;
		} else {
			end = c;
			while (end < s.size() && s[end] != ',' && s[end] != '}' && !isspace((unsigned char)s[end])) end++;
			val = s.substr(c, end - c);
		}
		p = end;
		if (board_only && !of_board(key.c_str())) continue;
		if (text_key(key)) {  // a remap: "map.snes.b": "Y"
			rm_settings_set_text(key.c_str(), val.c_str());
			continue;
		}
		size_t at = key.find('@');
		if (at != std::string::npos) {  // per-system override: "game.aspect@nes"
			std::string base = key.substr(0, at), sys = key.substr(at + 1);
			const rm_setting_def_t* d = rm_settings_def(base.c_str());
			int v;
			if (d && overridable(d->key) && !sys.empty() && parse_value(*d, val, &v)) g_override[key] = v;
			continue;
		}
		const rm_setting_def_t* d = rm_settings_def(key.c_str());
		int v;
		if (d && parse_value(*d, val, &v)) rm_settings_set(d->key, v);
	}
}

const char* const* rm_settings_choices(const char* key) {
	ensure_init();
	const int i = index_of(key);
	return i < 0 || RM_SETTINGS[i].type != RM_SET_CHOICE ? nullptr : choices_of(RM_SETTINGS[i]);
}

void rm_settings_set_choices(const char* key, const char* const* choices) {
	ensure_init();
	int i = index_of(key);
	if (i < 0 || RM_SETTINGS[i].type != RM_SET_CHOICE) return;
	g_choices[i] = choices;
	if (!valid(RM_SETTINGS[i], g_value[i])) g_value[i] = 0;
}

namespace {

bool parse_value(const rm_setting_def_t& d, const std::string& val, int* out) {
	switch (d.type) {
		case RM_SET_BOOL:
			if (val == "true" || val == "1") return *out = 1, true;
			if (val == "false" || val == "0") return *out = 0, true;
			return false;
		case RM_SET_CHOICE:
			for (int k = 0; choices_of(d)[k]; k++)
				if (!strcasecmp(choices_of(d)[k], val.c_str())) return *out = k, true;
			return false;
		case RM_SET_RANGE: {
			char* e;
			long v = strtol(val.c_str(), &e, 10);
			if (*e || val.empty()) return false;
			*out = (int)(v < d.min ? d.min : v > d.max ? d.max : v);
			return true;
		}
	}
	return false;
}

}  // namespace
