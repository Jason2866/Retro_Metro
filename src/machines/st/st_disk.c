// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "machines/st/st_disk.h"

#include <stdlib.h>
#include <string.h>

#define TRACK_BYTES 6250  // at 300 turns a minute and 250 kbit/s

static uint32_t le16(const uint8_t* p) {
	return p[0] | (uint32_t)p[1] << 8;
}
static uint32_t le32(const uint8_t* p) {
	return le16(p) | le16(p + 2) << 16;
}

static uint16_t crc16(uint16_t crc, uint8_t b) {
	crc ^= (uint16_t)(b << 8);
	for (int i = 0; i < 8; i++) crc = (uint16_t)(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1);
	return crc;
}

// As TOS formats them: sector 1 first, evenly spread
static void usual_id(st_sector_t* s, int track, int side, int number, int spt) {
	s->id[0] = (uint8_t)track;
	s->id[1] = (uint8_t)side;
	s->id[2] = (uint8_t)number;
	s->id[3] = 2;
	uint16_t crc = 0xffff;
	for (int i = 0; i < 3; i++) crc = crc16(crc, 0xa1);
	crc = crc16(crc, 0xfe);
	for (int i = 0; i < 4; i++) crc = crc16(crc, s->id[i]);
	s->id[4] = crc >> 8;
	s->id[5] = (uint8_t)crc;
	s->at = (uint16_t)(80 + (number - 1) * ((TRACK_BYTES - 90) / spt));
}

static bool open_plain(st_disk_t* d) {
	const size_t n = d->size / 512;
	d->sectors = calloc(n + 1, sizeof(st_sector_t));
	if (!d->sectors) return false;
	for (size_t i = 0; i < n; i++) {
		const int track = (int)(i / (d->spt * d->sides)), side = (int)(i / d->spt % d->sides);
		if (track >= ST_DISK_TRACKS) break;
		st_track_t* t = &d->track[track * 2 + side];
		if (!t->count) t->sector = &d->sectors[i];
		t->count++;
		d->sectors[i].data = d->data + i * 512;
		usual_id(&d->sectors[i], track, side, (int)(i % d->spt) + 1, d->spt);
	}
	return true;
}

// The file: a header of 16 bytes, then for every track 16 bytes about it and,
// if it isn't an ordinary one, 16 bytes about each sector, the masks of the
// fuzzy sectors, the track as a whole, and the sectors' data.
static bool open_stx(st_disk_t* d) {
	const uint8_t* f = d->data;
	if (d->size < 16 || memcmp(f, "RSY", 4)) return false;
	size_t total = 0;
	for (int pass = 0; pass < 2; pass++) {  // counts, then fills in
		size_t at = 16, used = 0;
		for (int i = 0; i < f[10] && at + 16 <= d->size; i++) {
			const uint8_t* h = f + at;
			const size_t record = le32(h), fuzzy = le32(h + 4), count = le16(h + 8), flags = le16(h + 10);
			// What is left is compared, not sums: they could wrap in 32 bits
			if (record < 16 || record > d->size - at || count > 255) return false;
			if (!pass) {
				total += count;
				at += record;
				continue;
			}
			const int track = h[14] & 0x7f, side = h[14] >> 7;
			st_track_t* t = &d->track[track * 2 + side];
			const uint8_t* const end = h + record;
			at += record;
			if (track >= ST_DISK_TRACKS) continue;
			t->length = (uint16_t)le16(h + 12);
			t->sector = &d->sectors[used];
			t->count = (uint16_t)count;
			used += count;
			if (!(flags & 1)) {  // sectors of 512 bytes, from 1 on
				for (size_t k = 0; k < count; k++) {
					st_sector_t* s = &t->sector[k];
					usual_id(s, track, side, (int)k + 1, (int)count);
					uint8_t* data = d->data + (h - f) + 16 + k * 512;
					s->data = data + 512 <= end ? data : NULL;
				}
				continue;
			}
			if (count * 16 > record - 16 || fuzzy > record - 16 - count * 16) return false;
			const uint8_t* mask = h + 16 + count * 16;
			const uint8_t* const data = mask + fuzzy;
			const uint8_t* p = data;
			if (flags & 0x40) {
				if (flags & 0x80) p += 2;  // where the first sync is
				if (p + 2 <= end && p + 2 + le16(p) <= end) {
					t->image_size = (uint16_t)le16(p);
					t->image = p + 2;
				}
			}
			for (size_t k = 0; k < count; k++) {
				const uint8_t* e = h + 16 + k * 16;
				st_sector_t* s = &t->sector[k];
				memcpy(s->id, e + 8, 6);
				s->status = e[14] & 0x38;
				s->at = (uint16_t)(le16(e + 4) / 8);
				s->time = (uint16_t)le16(e + 6);
				const int size = st_sector_size(s);
				if (e[14] & 0x10) continue;  // a header without data
				const size_t offset = le32(e), room = (size_t)(end - data);
				if (offset <= room && (size_t)size <= room - offset) s->data = d->data + (data - f) + offset;
				if (e[14] & 0x80) {
					if (size > data - mask) continue;
					s->fuzzy = mask;
					d->fuzzy = true;
					mask += size;
				}
			}
		}
		if (!pass && !(d->sectors = calloc(total + 1, sizeof(st_sector_t)))) return false;
	}
	return total > 0;
}

// Sectors numbered from 1, all of them whole, of 512 bytes and as fast as
// usual. (Some protections have sectors that are 5 % slower or faster.)
static bool is_usual(const st_track_t* t, int number) {
	uint32_t seen = 0;
	if (t->count < 8 || t->count > 11) return false;
	for (int i = 0; i < t->count; i++) {
		const st_sector_t* s = &t->sector[i];
		if (s->id[0] != number / 2 || s->id[1] != number % 2 || s->id[2] < 1 || s->id[2] > t->count) return false;
		if (s->id[3] != 2 || s->status || !s->data || s->fuzzy) return false;
		if (s->time && (s->time < 16384 * 98 / 100 || s->time > 16384 * 102 / 100)) return false;
		seen |= 1u << s->id[2];
	}
	return seen == (2u << t->count) - 2;
}

bool st_disk_open(st_disk_t* d) {
	d->sectors = NULL;
	d->written = d->changed = d->fuzzy = false;
	d->parts = calloc(d->size / ST_DISK_PART / 8 + 1, 1);
	if (!d->parts) return false;
	d->track = calloc(ST_DISK_TRACKS * 2 + 2 * 128, sizeof(st_track_t));  // a damaged file can name track 127
	if (!d->track || !(d->spt ? open_plain(d) : open_stx(d))) return st_disk_close(d), false;
	for (int i = 0; i < ST_DISK_TRACKS * 2; i++) {
		if (d->track[i].length < 1000) d->track[i].length = TRACK_BYTES;
		d->track[i].usual = is_usual(&d->track[i], i);
	}
	return true;
}

void st_disk_write(st_disk_t* d) {
	if (d->written) return;
	d->written = true;
	if (d->original || !(d->original = malloc(d->size))) return;
	memcpy(d->original, d->data, d->size);
}

void st_disk_wrote(st_disk_t* d, const uint8_t* at, int n) {
	d->changed = true;
	const size_t from = (size_t)(at - d->data);  // a sector of an .stx image can be in two parts
	for (size_t i = from / ST_DISK_PART; i <= (from + n - 1) / ST_DISK_PART; i++) d->parts[i / 8] |= 1 << i % 8;
}

void st_disk_close(st_disk_t* d) {
	free(d->parts);
	d->parts = NULL;
	free(d->original);
	d->original = NULL;
	free(d->track);
	free(d->sectors);
	d->track = NULL;
	d->sectors = NULL;
}
