// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "arch/rm_psram.h"  // Retro_Metro
#include "game/rm_game.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <algorithm>
#include <string>

#include "catalog/rm_systems.h"
#include "input/rm_controls.h"
#include "rom/rm_rom_loader.h"
#include "settings/rm_settings.h"

namespace {

const uint32_t MAX_ROM = 8 * 1024 * 1024;
const int MAX_CATCH_UP = 6;  // frames; further behind (a stall), skip ahead instead of racing

struct Game {
	bool active = false, paused = false;
	bool hold_release = false;    // just resumed: buttons still held don't reach the game
	std::string path;            // the game file
	std::string program;         // the name of the player's program
	bool program_saved = false;  // one was kept: see rm_game_take_program_saved()
	uint32_t select_since = 0;    // "Hold Select" hotkey
	rm_game_platform_t p{};
	const rm_machine_t* m = nullptr;
	std::string sys, stem, title;
	rm_rom_t rom{};
	rm_video_format_t fmt{};
	rm_video_rect_t rect{};
	bool refit = false;           // the next present() clears the borders
	const uint16_t* swapped = nullptr;  // the last picture, if the platform has its buffer now
	uint16_t vx = 0, vy = 0, vw = RM_SCREEN_W, vh = RM_SCREEN_H;  // the viewport
	uint32_t start_ms = 0;        // pacing: frame N is due at start_ms + N / fps
	uint64_t frames = 0;
	uint64_t last_battery = 0;    // frame of the last battery-save check
};
Game g;
RM_PSRAM_ARRAY(int16_t, g_audio, RM_MACHINE_AUDIO_MAX, );  // Retro_Metro: in PSRAM (src/arch/rm_psram.h)

// Frame-pacing diagnostics for the board's periodic log (rm_game_frame_stats):
// frames run beyond the one due this tick (catch-up), and frames jumped over
// when the skip-ahead branch fires after a stall.
static uint64_t s_catchup_frames = 0, s_skipped_frames = 0;

uint32_t now() {
	return g.p.now_ms(g.p.ctx);
}

bool exists(const std::string& path) {
	struct stat st;
	return stat(path.c_str(), &st) == 0;
}

std::string slot_path() {
	return g.stem + ".state" + std::to_string(rm_settings_get("game.slot"));
}

// `drawn`: the machine has made a new picture since the last call.
void present(bool refit, bool drawn) {
	const uint16_t* bits = g.p.present_1bit && g.m->frame_1bit ? g.m->frame_1bit() : nullptr;
	if (bits && g.p.present_1bit(bits, &g.fmt, &g.rect, refit, g.p.ctx)) return;
	if (drawn) {
		g.swapped = nullptr;
		if (g.p.present_swap && g.m->draw_to) {
			uint16_t* const frame = (uint16_t*)g.m->frame();
			if (uint16_t* const next = g.p.present_swap(frame, &g.fmt, &g.rect, refit, g.p.ctx)) {
				g.m->draw_to(next);
				g.swapped = frame;
				return;
			}
		}
	}
	if (g.p.present) g.p.present(g.swapped ? g.swapped : g.m->frame(), &g.fmt, &g.rect, refit, g.p.ctx);
}

// The picture's size and shape this frame, fitted with this system's video settings.
void fit() {
	const char* id = g.sys.c_str();
	const rm_video_format_t* f = g.m->video_format ? g.m->video_format() : rm_video_system_format(id);
	if (!f) f = &g.fmt;  // no table entry: keep what we had (the machine's w x h, set at start)
	g.fmt = *f;
	rm_video_fit(&g.fmt, (rm_aspect_mode_t)rm_settings_get_for("game.aspect", id),
	             rm_settings_get_for("game.overscan", id), g.vw, g.vh, &g.rect);
	g.rect.dst_x += g.vx;
	g.rect.dst_y += g.vy;
	g.refit = true;
}

uint64_t frames_due() {
	return (uint64_t)((uint32_t)(now() - g.start_ms) * g.m->fps / 1000.0);
}

// The file for a program of this name: in the player's folder, with the
// characters that a FAT card doesn't take replaced.
std::string program_path(const char* name) {
	std::string n = name;
	for (char& c : n)
		if ((unsigned char)c < 0x20 || strchr("\\/:*?\"<>|", c)) c = '-';
	n.erase(0, n.find_first_not_of(" ."));
	n.erase(n.find_last_not_of(" .") + 1);
	if (n.empty()) return "";
	std::string dir = g.path.substr(0, g.path.rfind('/'));
	if (!rm_is_own_program(g.path.c_str())) dir += "/" RM_PROGRAMS_FOLDER;
	return dir + "/" + n + g.m->program_ext;
}

void restart_pacing() {
	g.start_ms = now() - (uint32_t)(g.frames * 1000.0 / g.m->fps);
}

}  // namespace

bool rm_game_start(const rm_game_platform_t* platform, const char* system_id, const char* rom_path,
                   const char* saves_stem, const char* title, char* err, size_t cap) {
	if (g.active) rm_game_stop();
	const rm_machine_t* m = rm_machine_for(system_id);
	if (!m) return snprintf(err, cap, "No emulator for this system yet"), false;
	if (!m->start_file) {
		rm_rom_status_t st = rm_rom_load(rom_path, rm_system_by_id(system_id), MAX_ROM, &g.rom);
		if (st != RM_ROM_OK) return snprintf(err, cap, "%s", rm_rom_status_str(st)), false;
	}
	g.p = *platform;
	g.swapped = nullptr;
	g.m = m;
	g.sys = system_id;
	g.stem = saves_stem ? saves_stem : "";
	g.path = rom_path;
	g.program.clear();
	if (rm_is_own_program(rom_path)) {
		g.program = g.path.substr(g.path.rfind('/') + 1);
		g.program.resize(std::min(g.program.size(), g.program.rfind('.')));
	}
	g.title = title ? title : g.rom.name;
	std::string sav = g.stem.empty() ? "" : g.stem + ".sav";
	bool ok =
		m->start_file
	        ? m->start_file(rom_path, RM_GAME_SAMPLE_RATE, sav.empty() ? nullptr : sav.c_str(), err, cap)
	        : m->start(g.rom.data, g.rom.size, RM_GAME_SAMPLE_RATE, sav.empty() ? nullptr : sav.c_str(), err, cap);
	if (!ok) {
		rm_rom_free(&g.rom);
		return false;
	}
	m->configure(system_id);
	// The state slot is one setting for every game: start each game on its
	// highest-numbered saved slot (slot 1 if it has none), so its own saves
	// are what the menu shows.
	if (!g.stem.empty()) {
		int slot = 1;
		for (int i = 4; i >= 1; i--)
			if (exists(g.stem + ".state" + std::to_string(i))) {
				slot = i;
				break;
			}
		rm_settings_set("game.slot", slot);
	}
	if (!g.stem.empty() && rm_settings_get("game.autoload") && exists(g.stem + ".auto"))
		m->state_load((g.stem + ".auto").c_str());
	g.fmt = rm_video_format_t{m->w, m->h, 0, 0, 0, 0, 0, 0};
	fit();
	g.active = true;
	g.paused = g.hold_release = false;
	g.select_since = 0;
	g.frames = g.last_battery = 0;
	s_catchup_frames = s_skipped_frames = 0;
	restart_pacing();
	if (g.p.audio_resume) g.p.audio_resume(g.p.ctx);
	return true;
}

void rm_game_stop(void) {
	if (!g.active) return;
	if (g.p.audio_pause) g.p.audio_pause(g.p.ctx);
	if (!g.stem.empty() && rm_settings_get("game.autosave")) g.m->state_save((g.stem + ".auto").c_str());
	g.m->stop();  // writes the battery save if it changed
	rm_rom_free(&g.rom);
	g.active = g.paused = false;
}

bool rm_game_active(void) {
	return g.active;
}
bool rm_game_paused(void) {
	return g.active && g.paused;
}

rm_game_event_t rm_game_tick(uint32_t held) {
	if (!g.active || g.paused) return RM_GAME_IDLE;

	// Hotkey: Select + Start together, or Select held 0.8 s ("input.hotkey");
	// a controller's Home button always.
	bool hotkey = (held & RM_BTN_MENU) != 0;
	if (rm_settings_get("input.hotkey") == 0) {
		hotkey |= (held & (RM_BTN_SELECT | RM_BTN_START)) == (RM_BTN_SELECT | RM_BTN_START);
	} else if (held & RM_BTN_SELECT) {
		if (!g.select_since) g.select_since = now() | 1;
		hotkey |= now() - g.select_since >= RM_GAME_HOLD_SELECT_MS;
	} else {
		g.select_since = 0;
	}
	if (hotkey && !g.hold_release) {
		g.select_since = 0;
		return RM_GAME_MENU;
	}
	if (g.hold_release) {  // the buttons that closed the menu don't reach the game
		if (held) held = 0;
		else g.hold_release = false;
	}

	const rm_machine_t* m = g.m;
	m->set_buttons(rm_controls_apply(g.sys.c_str(), held));  // this system's buttons, with the player's remaps
	uint64_t due = frames_due();
	if (due > g.frames + MAX_CATCH_UP) {  // fell behind: skip ahead
		s_skipped_frames += due - g.frames - 1;  // the frames jumped over, never emulated
		g.frames = due - 1;
		restart_pacing();
	}
	bool ran = false;
	uint32_t catchup = 0;
	while (g.frames < due) {
		if (m->skip_video) m->skip_video(g.frames + 1 < due);  // behind: draw only the frame shown
		m->run_frame();
		uint32_t n = m->audio(g_audio, RM_MACHINE_AUDIO_MAX);
		if (g.p.audio) g.p.audio(g_audio, n, g.p.ctx);
		g.frames++;
		ran = true;
		catchup++;
	}
	// Every frame past the first this tick ran to catch up to the clock.
	if (catchup > 1) s_catchup_frames += catchup - 1;
	if (ran) {
		if (m->video_format && memcmp(m->video_format(), &g.fmt, sizeof(g.fmt))) fit();  // the game changed video mode
		present(g.refit, true);
		g.refit = false;
		// Keep the battery save current: a power cut loses at most a few seconds.
		if ((g.frames - g.last_battery) * 1000.0 / m->fps >= RM_GAME_BATTERY_SAVE_MS && (!m->may_save || m->may_save())) {
			m->save();
			g.last_battery = g.frames;
		}
	}
	return RM_GAME_RUNNING;
}

void rm_game_pause(void) {
	if (!g.active || g.paused) return;
	g.paused = true;
	if (g.p.audio_pause) g.p.audio_pause(g.p.ctx);
	g.m->save();  // a natural moment for the battery save
}

void rm_game_resume(void) {
	if (!g.active || !g.paused) return;
	g.paused = false;
	g.hold_release = true;
	g.m->configure(g.sys.c_str());  // settings may have changed in the menu (palette...)
	fit();  // ...and video settings
	restart_pacing();  // carry on from the paused frame, not from the clock
	if (g.p.audio_resume) g.p.audio_resume(g.p.ctx);
	// Show the picture again at once (the menu covered it).
	present(true, false);
	g.refit = false;
}

rm_game_action_t rm_game_action(const char* id, char* note, size_t cap) {
	if (!g.active || !id) return RM_GAME_ACTION_UNKNOWN;
	int slot = rm_settings_get("game.slot");
	if (!strcmp(id, "game.save")) {
		bool ok = !g.stem.empty() && g.m->state_save(slot_path().c_str());
		snprintf(note, cap, ok ? "Saved to slot %d" : "Couldn't save to slot %d", slot);
		return RM_GAME_ACTION_DONE;
	}
	if (!strcmp(id, "game.load")) {
		if (g.stem.empty() || !exists(slot_path())) return RM_GAME_ACTION_DECLINED;
		bool ok = g.m->state_load(slot_path().c_str());
		const char* why = ok || !g.m->state_load_error ? nullptr : g.m->state_load_error();
		if (why) snprintf(note, cap, "Couldn't load slot %d: %s", slot, why);
		else snprintf(note, cap, ok ? "Loaded slot %d" : "Couldn't load slot %d", slot);
		return RM_GAME_ACTION_DONE;
	}
	if (!strcmp(id, "game.reset")) {
		g.m->reset();
		snprintf(note, cap, "Reset");
		return RM_GAME_ACTION_DONE;
	}
	if (!strncmp(id, "game.program:", 13) && g.m->program_save) {
		const std::string path = program_path(id + 13);
		bool ok = !path.empty();
		if (ok) {
			mkdir(path.substr(0, path.rfind('/')).c_str(), 0777);
			ok = g.m->program_save(path.c_str());
		}
		if (ok) {
			g.program = path.substr(path.rfind('/') + 1);
			g.program.resize(g.program.size() - strlen(g.m->program_ext));
			g.program_saved = true;
			snprintf(note, cap, "Saved as \"%s\"", g.program.c_str());
		} else {
			snprintf(note, cap, "Couldn't save the program");
		}
		return RM_GAME_ACTION_DONE;
	}
	if (!strcmp(id, "game.quit")) return RM_GAME_ACTION_QUIT;
	return RM_GAME_ACTION_UNKNOWN;
}

void rm_game_slot_info(char* out, size_t cap) {
	struct stat st;
	if (!g.active || g.stem.empty() || stat(slot_path().c_str(), &st) != 0) {
		snprintf(out, cap, "Empty");
		return;
	}
	char when[32];
	time_t t = st.st_mtime;
	strftime(when, sizeof(when), "%b %d  %H:%M", localtime(&t));
	snprintf(out, cap, "Saved %s", when);
}

void rm_game_set_viewport(uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
	if (!w || !h || x + w > RM_SCREEN_W || y + h > RM_SCREEN_H) x = y = 0, w = RM_SCREEN_W, h = RM_SCREEN_H;
	g.vx = x;
	g.vy = y;
	g.vw = w;
	g.vh = h;
}

const char* rm_game_title(void) {
	return g.title.c_str();
}
const char* rm_game_system(void) {
	return g.sys.c_str();
}
const rm_machine_t* rm_game_machine(void) {
	return g.active ? g.m : nullptr;
}
uint64_t rm_game_frames(void) {
	return g.frames;
}

bool rm_game_behind(void) {
	return g.active && !g.paused && frames_due() > g.frames;
}

void rm_game_frame_stats(uint64_t* catchup, uint64_t* skipped) {
	if (catchup) {
		*catchup = s_catchup_frames;
		s_catchup_frames = 0;
	}
	if (skipped) {
		*skipped = s_skipped_frames;
		s_skipped_frames = 0;
	}
}

bool rm_game_program_name(char* out, size_t cap) {
	if (!g.active || !g.m->program_save || !(rm_is_basic(g.path.c_str()) || rm_is_own_program(g.path.c_str())))
		return false;
	snprintf(out, cap, "%s", g.program.c_str());
	return true;
}

bool rm_game_program_exists(const char* name) {
	if (!g.active || !g.m->program_save) return false;
	const std::string path = program_path(name);
	return !path.empty() && exists(path);
}

bool rm_game_take_program_saved(void) {
	const bool was = g.program_saved;
	g.program_saved = false;
	return was;
}
