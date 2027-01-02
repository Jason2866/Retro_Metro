// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "catalog/rm_systems.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

// Order here is the order systems appear in the launcher.
// Extensions are what the planned cores load, plus .zip (a zip holding one
// ROM; the loader unpacks it). .7z is not accepted: too slow to unpack here.
const rm_system_info_t RM_SYSTEMS[] = {
	{"nes", "nes", "famicom", "Nintendo Entertainment System", "NES", ".nes .zip"},
	{"snes", "snes", "sfc", "Super Nintendo", "SNES", ".sfc .smc .zip"},
	{"gb", "gb", "", "Game Boy", "Game Boy", ".gb .zip"},
	{"gbc", "gbc", "", "Game Boy Color", "Game Boy Color", ".gbc .gb .zip"},
	{"gba", "gba", "", "Game Boy Advance", "GBA", ".gba .zip"},
	{"megadrive", "megadrive", "genesis", "Sega Genesis / Mega Drive", "Genesis", ".md .gen .bin .smd .zip"},
	{"mastersystem", "mastersystem", "sms", "Sega Master System", "Master System", ".sms .zip"},
	{"gamegear", "gamegear", "gg", "Sega Game Gear", "Game Gear", ".gg .zip"},
	{"pcengine", "pcengine", "tg16", "PC Engine / TurboGrafx-16", "PC Engine", ".pce .zip"},
	{"atari2600", "atari2600", "", "Atari 2600", "Atari 2600", ".a26 .bin .zip"},
	{"arcade", "arcade", "mame mame-libretro fbneo", "Arcade", "Arcade", ".zip"},
	{"zxspectrum", "zxspectrum", "spectrum zx", "Sinclair ZX Spectrum", "ZX Spectrum", ".tap .tzx .z80 .sna .zip"},
	{"atarist", "atarist", "st", "Atari ST", "Atari ST", ".st .msa .stx .zip"},
	{"amiga", "amiga", "amiga500", "Commodore Amiga", "Amiga", ".adf .adz .zip"},
	{"atarilynx", "atarilynx", "", "Atari Lynx", "Lynx", ".lnx .zip"},
	{"coleco", "coleco", "colecovision", "ColecoVision", "ColecoVision", ".col .rom .zip"},
	{"doom", "ports/doom", "doom", "Doom", "Doom", ".wad"},
};
const size_t RM_SYSTEM_COUNT = sizeof(RM_SYSTEMS) / sizeof(RM_SYSTEMS[0]);

const rm_system_info_t* rm_system_by_id(const char* id) {
	for (size_t i = 0; i < RM_SYSTEM_COUNT; i++) {
		if (!strcasecmp(RM_SYSTEMS[i].id, id)) return &RM_SYSTEMS[i];
	}
	return NULL;
}

// The arcade sets src/machines/arcade runs (by zip name), and what's known
// about each: the same for every card, so it's here rather than scraped
// (libretro's arcade database has only a title and a developer). Other
// sets in the folder aren't listed: they wouldn't start.
static const rm_arcade_set_t ARCADE_SETS[] = {
	{"pacman", "Pac-Man", "19800101T000000", "Namco", "Midway", "Maze", "1-2",
	 "Guide Pac-Man around a maze, eating every dot while four ghosts, Blinky, Pinky, Inky and Clyde, "
	 "chase him. Eat a power pellet in a corner and the tables turn: the ghosts go blue and can be eaten "
	 "for points. Bonus fruit appears twice a round."},
	{"mspacman", "Ms. Pac-Man", "19810101T000000", "General Computer Corporation", "Midway", "Maze", "1-2",
	 "The sequel, grown from an enhancement kit for Pac-Man: four new mazes with two escape tunnels, "
	 "ghosts that are harder to predict, bonus fruit that bounces around the maze, and short "
	 "intermissions between rounds."},
	{"galaga", "Galaga", "19810101T000000", "Namco", "Namco", "Shooter", "1-2",
	 "Fly a fighter along the bottom of the screen against swooping formations of insect-like aliens. "
	 "A Boss Galaga can capture your ship in its tractor beam: shoot the boss to win the ship back and "
	 "fly two fighters side by side for double the firepower. Every few stages, a bonus Challenging Stage."},
	{"dkong", "Donkey Kong", "19810101T000000", "Nintendo", "Nintendo of America", "Platform", "1-2",
	 "Jumpman, later known as Mario, climbs a building site to rescue Pauline from the giant ape Donkey "
	 "Kong. Jump the barrels and fireballs, grab a hammer to smash them, and make it to the top of "
	 "girders, conveyor belts, elevators and rivets."},
	{"btime", "BurgerTime", "19820101T000000", "Data East", "Data East", "Platform", "1-2",
	 "Chef Peter Pepper builds giant burgers by walking across buns, patties and lettuce to drop them "
	 "onto the plates below, while Mr. Hot Dog, Mr. Pickle and Mr. Egg chase him. A shake of pepper "
	 "stuns them for a moment; dropping a layer on them scores a bonus."},
	{"invaders", "Space Invaders", "19780101T000000", "Taito", "Midway", "Shooter", "1-2",
	 "Rows of aliens march side to side, stepping down toward the ground and firing as they come. "
	 "Move your laser cannon between four shields, which wear away under fire from both sides, and "
	 "pick the invaders off before they land. The fewer are left, the faster they move. Hit the "
	 "mystery ship for bonus points."},
};

const rm_arcade_set_t* rm_arcade_set(const char* filename) {
	const char* slash = strrchr(filename, '/');
	if (slash) filename = slash + 1;
	const char* dot = strrchr(filename, '.');
	size_t n = dot ? (size_t)(dot - filename) : strlen(filename);
	for (const auto& a : ARCADE_SETS)
		if (strlen(a.set) == n && !strncasecmp(a.set, filename, n)) return &a;
	return NULL;
}

const char* rm_arcade_title(const char* filename) {
	const rm_arcade_set_t* a = rm_arcade_set(filename);
	return a ? a->title : NULL;
}

bool rm_system_accepts(const rm_system_info_t* sys, const char* filename) {
	const char* dot = strrchr(filename, '.');
	if (!dot || dot == filename) return false;
	if (!strcmp(sys->id, "arcade") && !rm_arcade_title(filename)) return false;
	size_t n = strlen(dot);
	for (const char* p = sys->exts; *p;) {
		while (*p == ' ') p++;
		const char* e = p;
		while (*e && *e != ' ') e++;
		if ((size_t)(e - p) == n && !strncasecmp(p, dot, n)) return true;
		p = e;
	}
	return false;
}

bool rm_is_basic(const char* path) {
	const char* dot = strrchr(path, '.');
	return dot && !strcmp(dot, RM_BASIC_EXT);
}

bool rm_is_own_program(const char* path) {
	return strstr(path, "/" RM_PROGRAMS_FOLDER "/") != nullptr;
}

bool rm_tos_for_ste(const uint8_t h[RM_TOS_HEADER]) {
	const int version = h[2] << 8 | h[3];
	return !memcmp(h + 0x2c, "ETOS", 4) || version == 0x106 || version == 0x162 || h[2] == 2;
}

bool rm_read_tos_header(const char* path, uint8_t h[RM_TOS_HEADER]) {
	struct stat st;
	if (stat(path, &st) || st.st_size < 0x20000 || st.st_size > 0x100000) return false;
	FILE* f = fopen(path, "rb");
	if (!f) return false;
	const bool read = fread(h, 1, RM_TOS_HEADER, f) == RM_TOS_HEADER;
	fclose(f);
	// It starts with a branch, and has its own address in the ST's memory at 8
	return read && h[0] == 0x60 && !h[8] && (h[9] == 0xfc || h[9] == 0xe0) && !h[10] && !h[11];
}

bool rm_kickstart_version(const char* path, unsigned* version, unsigned* revision) {
	struct stat st;
	const long SIZE = 0x40000;
	if (stat(path, &st) || (st.st_size != SIZE && st.st_size != 2 * SIZE)) return false;
	uint8_t h[16];
	FILE* f = fopen(path, "rb");
	if (!f) return false;
	const bool read = fread(h, 1, sizeof(h), f) == sizeof(h);
	fclose(f);
	// All of them begin so; a TOS for the STE has the same size
	if (!read || h[0] != 0x11 || h[1] != (st.st_size == SIZE ? 0x11 : 0x14) || h[2] != 0x4e || h[3] != 0xf9) return false;
	*version = h[12] << 8 | h[13];
	*revision = h[14] << 8 | h[15];
	// 3.0 was made for newer processors only, and so were the later ones of 3.1
	return *version != 39 && *version <= 40 && (*version != 40 || *revision <= 63);
}

const char* const* rm_spectrum_rom_names(bool is128) {
	static const char* const ROM48[] = {"spectrum48.rom", "spec48.rom", "48.rom", nullptr};
	static const char* const ROM128[] = {"spectrum128.rom", "spec128uk.rom", "128.rom", nullptr};
	return is128 ? ROM128 : ROM48;
}
