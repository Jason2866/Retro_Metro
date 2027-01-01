// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Loads a game file into RAM for an emulator core: a plain ROM, or a .zip
// holding one, unpacked in memory. Nothing is written to the card.
//
// Zips: the stored (0) and deflate (8) methods, which is every ROM set in
// practice. The ROM picked from inside the zip is the first file whose
// extension the system accepts (rm_system_accepts, not counting .zip itself).
// If none match and the zip holds exactly one file, that one is used.
// Folders, "__MACOSX/" and dotfiles inside the zip are ignored. Encrypted
// and Zip64 archives are refused with a clear status.
//
// Inflate is miniz's tinfl. On the board it is the copy in the ESP32-P4's
// mask ROM (esp_rom/include/miniz.h, no flash cost). The host harness links
// the vendored miniz in extras/tools/host_common/miniz.
//
// The whole ROM goes into one malloc() block, which the P4 core places in
// PSRAM (any malloc over 4 KB).
//
// Board-agnostic (stdio only); builds in the host harness
// (extras/tools/rom_loader_host).

#ifndef RM_ROM_LOADER_H
#define RM_ROM_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "catalog/rm_systems.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	RM_ROM_OK = 0,
	RM_ROM_OPEN_FAILED,      // file missing or unreadable
	RM_ROM_READ_ERROR,       // the card returned fewer bytes than expected
	RM_ROM_TOO_BIG,          // larger than max_size
	RM_ROM_NO_MEMORY,
	RM_ROM_EMPTY,            // a 0-byte file
	RM_ROM_ZIP_NO_ROM,       // no file in the zip that this system can run
	RM_ROM_ZIP_UNSUPPORTED,  // encrypted, Zip64, or a method other than store/deflate
	RM_ROM_ZIP_CORRUPT,      // bad headers or a deflate stream that won't decode
	RM_ROM_CRC_MISMATCH,     // unpacked fine but the CRC-32 is wrong
} rm_rom_status_t;

typedef struct {
	uint8_t* data;      // malloc'd; release with rm_rom_free()
	size_t size;
	uint32_t crc32;     // of the ROM data (from the zip, verified, or computed)
	char name[128];     // the ROM's file name (the zip member's, for a zip)
	bool from_zip;
	uint32_t load_ms;   // read + unpack time
} rm_rom_t;

// Loads `path`. `sys` chooses the file inside a zip (may be NULL: take the
// only file). `max_size` = 0 means no limit. On failure `out` is zeroed and
// nothing needs freeing.
rm_rom_status_t rm_rom_load(const char* path, const rm_system_info_t* sys, size_t max_size, rm_rom_t* out);

// One file from a zip, by its file name (the last path component, case
// ignored), for systems whose game is a set of files (arcade ROM sets).
// RM_ROM_ZIP_NO_ROM if the zip has no such file.
rm_rom_status_t rm_rom_load_member(const char* zip_path, const char* member, size_t max_size, rm_rom_t* out);

// Calls `fn` with each file name in a zip (the last path component; folders,
// "__MACOSX/" and dotfiles skipped).
rm_rom_status_t rm_rom_list_zip(const char* zip_path, void (*fn)(const char* name, void* ctx), void* ctx);
// The same with folders and a / in front ("/Disk 1/game.st"), which
// rm_rom_load_member() takes too: for zips with one name in several folders.
rm_rom_status_t rm_rom_list_zip_paths(const char* zip_path, void (*fn)(const char* path, void* ctx), void* ctx);

// Replaces a gzip file that is loaded in `rom` (an .adz is an .adf packed so) by
// what is in it. Its CRC-32 is checked and becomes the ROM's, so a packed file
// counts as the same game as the plain one. Anything that isn't gzip stays as it
// is. On failure `rom` is freed and zeroed.
rm_rom_status_t rm_rom_gunzip(rm_rom_t* rom, size_t max_size);

void rm_rom_free(rm_rom_t* rom);

// The game arena: a block someone else owns (`buf`, `cap` bytes), lent for
// one game. The ROM loader and the SNES core take their big buffers from
// it first, front to back (128-byte aligned), and fall back to malloc.
// Nothing in it is freed one by one: rm_rom_free() and the SNES core skip
// its pointers, and rm_arena_set(NULL, 0) after the game ends the loan.
// The board lends the launcher's 4.2 MB panorama block, which it never
// frees, so a game always has one big unfragmented block (a 4 MB SNES ROM,
// or a 2 MB one plus the SNES screen buffers).
void rm_arena_set(void* buf, size_t cap);
void* rm_arena_alloc(size_t n);  // NULL if it doesn't fit (or there's no arena)
bool rm_arena_owns(const void* p);

const char* rm_rom_status_str(rm_rom_status_t status);

// CRC-32 (zip/PNG polynomial), chainable: crc = rm_crc32(crc, buf, n), start at 0.
uint32_t rm_crc32(uint32_t crc, const void* buf, size_t n);

#ifdef __cplusplus
}
#endif

#endif  // RM_ROM_LOADER_H
