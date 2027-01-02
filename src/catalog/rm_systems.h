// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// The systems Retro_Metro knows, keyed by RetroPie folder name
// (extras/SD_CARD_LAYOUT.md). Board-agnostic: no Arduino or IDF includes, so
// it builds unchanged in the host harness (extras/tools/catalog_host).

#ifndef RM_SYSTEMS_H
#define RM_SYSTEMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	const char* id;          // RetroPie short name: "nes", "megadrive", "doom"
	const char* folder;      // where it lives under /roms: "nes", "ports/doom"
	const char* aliases;     // other frontends' folder names, space-separated
	const char* name;        // "Nintendo Entertainment System"
	const char* short_name;  // "NES"
	const char* exts;        // accepted file extensions, lowercase, space-separated
} rm_system_info_t;

extern const rm_system_info_t RM_SYSTEMS[];
extern const size_t RM_SYSTEM_COUNT;

// Look a system up by id (case-insensitive). NULL if unknown.
const rm_system_info_t* rm_system_by_id(const char* id);

// True if `filename`'s extension is one the system accepts (case-insensitive).
// Arcade: only the ROM sets Retro_Metro runs.
bool rm_system_accepts(const rm_system_info_t* sys, const char* filename);

// An arcade ROM set Retro_Metro runs, and what's known about it (fields as
// in a gamelist: release "19800101T000000", players "1-2").
typedef struct {
	const char *set, *title, *release, *developer, *publisher, *genre, *players, *desc;
} rm_arcade_set_t;

// By file name ("pacman.zip"); NULL if Retro_Metro doesn't run that set.
const rm_arcade_set_t* rm_arcade_set(const char* filename);

// Its title ("pacman.zip" -> "Pac-Man"), NULL if Retro_Metro doesn't run that set.
const char* rm_arcade_title(const char* filename);

// ---- The Spectrum, the Atari ST and the Amiga as computers ----
// Entries of the catalog that are no files: "48K BASIC.basic" and "128K
// BASIC.basic", or the ones of the ST and the Amiga below, start the machine with nothing
// loaded. What the player writes on the Spectrum is kept as a snapshot in this
// folder of the system's folder.
#define RM_BASIC_EXT ".basic"
#define RM_PROGRAMS_FOLDER "My programs"
bool rm_is_basic(const char* path);       // one of those entries
bool rm_is_own_program(const char* path);  // a file in RM_PROGRAMS_FOLDER
// The file names a Spectrum ROM may have in <card>/bios, up to NULL.
const char* const* rm_spectrum_rom_names(bool is128);
#define RM_ST_COLOR "Atari ST Color" RM_BASIC_EXT
#define RM_ST_MONO "Atari ST Monochrome" RM_BASIC_EXT
#define RM_ST_STE "Atari STE" RM_BASIC_EXT
#define RM_AMIGA_WORKBENCH "Amiga Workbench" RM_BASIC_EXT
// Whether a file is a Kickstart that an Amiga with a 68000 starts with. Reads its first bytes.
bool rm_kickstart_version(const char* path, unsigned* version, unsigned* revision);
#define RM_TOS_HEADER 0x30
// Reads a file's first bytes. False: it isn't an Atari's TOS.
bool rm_read_tos_header(const char* path, uint8_t h[RM_TOS_HEADER]);
bool rm_tos_for_ste(const uint8_t h[RM_TOS_HEADER]);  // whether an STE starts with it

#ifdef __cplusplus
}
#endif

#endif  // RM_SYSTEMS_H
