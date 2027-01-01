// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// The game catalog: what is on the SD card, ready for the launcher.
//
// rm_catalog_scan() walks <root>/roms/ in the RetroPie layout
// (extras/SD_CARD_LAYOUT.md):
//
//  1. Finds each known system's folder (or an alias), case-insensitively.
//  2. Lists the games: files with an accepted extension, in subfolders too.
//     Dotfiles, macOS "._" files, media/ and downloaded_images/ are skipped.
//  3. Merges the folder's gamelist.xml, if any: names, descriptions, art,
//     ratings. Entries marked hidden are dropped; entries for files that are
//     not on the card are ignored, as EmulationStation does.
//     Then media/scraped.xml (the on-board scraper's) fills what it left
//     empty: names, year, developer, publisher, genre, players.
//  4. Fills in art the gamelist didn't name from media/covers, screenshots,
//     marquees and videos, matched by ROM file name (ES-DE / Skyscraper's
//     media layout), so a gamelist.xml is optional.
//  5. Sorts each folder: subfolders first, then by name. Games with no
//     gamelist name get their file name with No-Intro tags removed
//     ("Tetris (JUE) (V1.1) [!].zip" -> "Tetris"), unless that would leave
//     two games in the folder with the same name.
//
// Uses only POSIX dirent/stdio, so it runs on the board against "/sdcard"
// and in the host harness against a mounted card. All strings live in a few
// large blocks, which the ESP32-P4 Arduino core puts in PSRAM (any malloc
// over 4 KB), keeping internal RAM free.

#ifndef RM_CATALOG_H
#define RM_CATALOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "catalog/rm_systems.h"

#define RM_ENTRY_NONE UINT32_MAX

// One game, or one subfolder of games. Strings are never NULL; "" = unknown.
typedef struct {
	const char* path;       // relative to the system folder: "Shooters/Foo.nes"
	const char* file;       // the last path component: "Foo.nes"
	const char* name;       // display name
	const char* desc;
	const char* image;      // absolute paths ("/sdcard/roms/nes/media/...")
	const char* thumbnail;
	const char* marquee;
	const char* video;
	const char* developer;
	const char* publisher;
	const char* genre;
	const char* players;    // "1", "1-2", as the gamelist wrote it
	const char* release;    // ES format "19850913T000000"; see rm_release_year()
	float rating;           // 0..1, or -1 if unknown
	uint32_t parent;        // index of the containing folder, RM_ENTRY_NONE = top
	uint32_t first_child;   // folders: their children are entries
	uint32_t child_count;   //   [first_child, first_child + child_count)
	uint32_t game_count;    // folders: games inside, at any depth
	uint8_t is_folder;
	uint8_t favorite;
	uint8_t in_gamelist;    // a gamelist.xml entry matched this file
	uint8_t builtin;        // no file: starts the computer itself (rm_is_basic())
} rm_entry_t;

typedef struct {
	const rm_system_info_t* info;
	const char* dir;        // absolute path as found on the card ("/sdcard/roms/GBC")
	rm_entry_t* entries;    // sorted; the top level is [0, top_count)
	uint32_t entry_count;
	uint32_t top_count;
	uint32_t game_count;
	// Scan statistics, for the self-test and for telling the user what was skipped.
	uint32_t skipped_files;      // files with an extension this system doesn't take
	int32_t gamelist_entries;    // -1 = no gamelist.xml
	uint32_t gamelist_matched;
	uint32_t gamelist_missing;   // entries whose file is not on the card
	uint32_t hidden;             // dropped because the gamelist marks them hidden
	uint32_t media_by_name;      // art found in media/ by file name
	uint32_t scan_ms;
} rm_system_t;

typedef void (*rm_catalog_log_fn)(const char* line);

// Scans <root>/roms. `root` is "/sdcard" on the board. Replaces any previous
// catalog. Returns the number of systems that have at least one game; 0 with
// rm_catalog_error() set if /roms could not be read or memory ran out.
// `log` (may be NULL) gets one line per system plus anything odd.
size_t rm_catalog_scan(const char* root, rm_catalog_log_fn log);

// Scans one system's folder again and leaves the others: quick, after adding
// a file to it. Its entries move (index again), and its old ones keep their
// memory until the next full scan. False if it isn't in the catalog.
bool rm_catalog_rescan_system(const char* id);

const char* rm_catalog_error(void);
size_t rm_catalog_system_count(void);           // systems with games, in RM_SYSTEMS order
const rm_system_t* rm_catalog_system(size_t i);
size_t rm_catalog_memory_used(void);            // bytes held by the catalog
void rm_catalog_free(void);

// The pictures' folders that the last full scan read by itself (media/covers and the
// like), with each file's size and time, so that nobody has to read them from the card
// again right after it: `dir` as in the entries' paths. False if it isn't one of them.
struct stat;
bool rm_catalog_pictures(const char* dir, void (*fn)(void* ctx, const char* name, const struct stat* st), void* ctx);
void rm_catalog_forget_pictures(void);  // the files may change from now on, and they take memory

// ---- Favorites ----
// A game is a favorite if its gamelist.xml says so, unless the player
// changed it on the board: those changes are kept in
// <root>/retro_metro/favorites.txt ("+nes/Foo.nes" or "-nes/Foo.nes", one a
// line), applied after each scan. Games are never written to gamelist.xml.
//
// The Favorites category is the last system whenever there are others, even
// with no favorites yet (so marking one never moves the systems around): a
// flat list of every favorite game, each standing for the game in its own
// system. Resolve one before playing it or reading its system's settings.
#define RM_FAVORITES_ID "favorites"
bool rm_catalog_is_favorites(const rm_system_t* sys);
// The system and entry a Favorites entry stands for; any other: itself.
void rm_catalog_resolve(const rm_system_t* sys, uint32_t entry, const rm_system_t** out_sys, uint32_t* out_entry);
// Marks a game a favorite or not (a Favorites entry: the game it stands
// for), refreshes the Favorites category (its entries move: index again)
// and saves favorites.txt. False if the file couldn't be written (the
// change still holds until the next scan).
bool rm_catalog_set_favorite(const rm_system_t* sys, uint32_t entry, bool on);

// Absolute path of an entry's file, for the emulator to open.
bool rm_catalog_entry_path(const rm_system_t* sys, const rm_entry_t* e, char* out, size_t cap);

// Year from an ES release date ("19850913T000000" -> 1985), 0 if none.
int rm_release_year(const char* release);

// Display title from a file name: drops the extension and trailing
// (...)/[...] tags. Exposed for the host tests.
void rm_title_from_file(const char* file, char* out, size_t cap);

#endif  // RM_CATALOG_H
