// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// A floppy disk as the controller sees it: tracks with sectors at places on
// them. From plain images (.st: sectors one after the other) or from .stx
// (Pasti), which also has what copy protections look for: sectors with odd
// numbers, wrong checksums or bits that read differently each time, and where
// on the track they are.

#ifndef ST_DISK_H
#define ST_DISK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ST_DISK_TRACKS 86
#define ST_DISK_PART 512

typedef struct {
	uint8_t id[6];         // track, side, number, size code, checksum
	uint8_t status;        // of the controller after reading it: 0x08 checksum, 0x10 no data, 0x20 deleted
	uint16_t at;           // where its header is, in bytes from the index hole
	uint16_t time;         // to read the data, in microseconds; 0: as usual
	uint8_t* data;         // NULL: none
	const uint8_t* fuzzy;  // a bit that is 0 reads at random; NULL: none do
} st_sector_t;

typedef struct {
	st_sector_t* sector;
	uint16_t count;
	uint16_t length;       // in bytes
	const uint8_t* image;  // the whole track as read; NULL: not known
	uint16_t image_size;
	bool usual;            // nothing on it that a copy protection could look for: may be read faster
} st_track_t;

typedef struct {
	uint8_t* data;  // the file, kept by the caller while the disk is in use
	size_t size;
	uint16_t spt, sides;  // of a plain image; spt 0: .stx
	bool fuzzy;  // it has sectors that read differently each time
	bool written;
	bool changed;  // the ST has written to it since the caller last cleared this
	uint8_t* parts;  // the parts of ST_DISK_PART bytes of the file that differ from the original: a bit each
	uint8_t* original;  // the file before the first write; NULL: never written to, or no memory
	st_track_t* track;  // ST_DISK_TRACKS * 2: track * 2 + side
	st_sector_t* sectors;
} st_disk_t;

bool st_disk_open(st_disk_t* d);  // data, size, spt and sides are set; false: damaged, or no memory
void st_disk_close(st_disk_t* d);
void st_disk_write(st_disk_t* d);  // call before `data` is changed
void st_disk_wrote(st_disk_t* d, const uint8_t* at, int n);  // and this after it: where in `data`

static inline int st_sector_size(const st_sector_t* s) {
	return 128 << (s->id[3] & 3);
}

#ifdef __cplusplus
}
#endif

#endif  // ST_DISK_H
