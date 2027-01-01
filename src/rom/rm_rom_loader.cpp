// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "rom/rm_rom_loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <chrono>
#include <string>

// The board: esp_rom/include/miniz.h, whose functions live in the P4's mask
// ROM. The host: extras/tools/host_common/miniz.
// No zlib-style macro names: miniz would otherwise #define crc32 (a field
// name here). The ROM header already sets this.
#ifndef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#endif
#include "miniz.h"

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

namespace {

// rm_arena_set(): a block someone else owns, handed out front to back.
uint8_t* g_arena;
size_t g_arena_cap, g_arena_used;

uint8_t* rom_alloc(size_t n) {
	if (void* p = rm_arena_alloc(n)) return (uint8_t*)p;
	return (uint8_t*)malloc(n);
}

void rom_release(uint8_t* p) {
	if (!rm_arena_owns(p)) free(p);
}


const size_t IN_CHUNK = 32 * 1024;  // compressed bytes read per fread

uint32_t now_ms() {
	using namespace std::chrono;
	return (uint32_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

uint16_t le16(const uint8_t* p) {
	return (uint16_t)(p[0] | (p[1] << 8));
}
uint32_t le32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// The decompressor state is ~11 KB of tables touched for every symbol: keep
// it in internal RAM on the board rather than letting malloc pick PSRAM.
// MALLOC_CAP_DMA leaves out the LP SRAM, which counts as internal but is
// uncached and slower than PSRAM.
void* fast_alloc(size_t n) {
#ifdef ESP_PLATFORM
	void* p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
	if (p) return p;
#endif
	return malloc(n);
}

bool read_at(FILE* f, long off, void* buf, size_t n) {
	return fseek(f, off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
}

const char* base_name(const char* path) {
	const char* s = strrchr(path, '/');
	return s ? s + 1 : path;
}

void set_name(rm_rom_t* out, const char* name, size_t len) {
	if (len >= sizeof(out->name)) len = sizeof(out->name) - 1;
	memcpy(out->name, name, len);
	out->name[len] = 0;
}

bool has_ext(const char* name, size_t len, const char* ext) {
	size_t el = strlen(ext);
	return len > el && !strncasecmp(name + len - el, ext, el);
}

// Offset of the last path component in a zip name (zip paths use '/').
size_t leaf_offset(const char* name, size_t len) {
	size_t i = len;
	while (i > 0 && name[i - 1] != '/') i--;
	return i;
}

struct Member {
	uint16_t flags, method;
	uint32_t crc, csize, usize, local_off;
	const char* name;  // points into the central directory buffer (not NUL-terminated)
	size_t name_len;
};

// Calls `fn(m)` for each file in the central directory (folders, macOS
// resource forks and dotfiles skipped) until it returns true.
template <typename F>
rm_rom_status_t for_each_member(const uint8_t* cd, size_t cd_size, uint16_t count, F fn) {
	size_t p = 0;
	for (uint16_t i = 0; i < count; i++) {
		if (p + 46 > cd_size || le32(cd + p) != 0x02014b50) return RM_ROM_ZIP_CORRUPT;
		Member m;
		m.flags = le16(cd + p + 8);
		m.method = le16(cd + p + 10);
		m.crc = le32(cd + p + 16);
		m.csize = le32(cd + p + 20);
		m.usize = le32(cd + p + 24);
		uint16_t nlen = le16(cd + p + 28), xlen = le16(cd + p + 30), clen = le16(cd + p + 32);
		m.local_off = le32(cd + p + 42);
		if (p + 46 + nlen > cd_size) return RM_ROM_ZIP_CORRUPT;
		m.name = (const char*)cd + p + 46;
		m.name_len = nlen;
		p += 46 + (size_t)nlen + xlen + clen;

		if (nlen == 0 || m.name[nlen - 1] == '/') continue;
		if (nlen >= 9 && !strncmp(m.name, "__MACOSX/", 9)) continue;
		if (m.name[leaf_offset(m.name, nlen)] == '.') continue;
		if (fn(m)) break;
	}
	return RM_ROM_OK;
}

// `want`: the member whose file name (last path component) is this,
// ignoring case; with a / in front, the member with exactly this path. Otherwise the first `sys` accepts, else the only file.
rm_rom_status_t pick_member(const uint8_t* cd, size_t cd_size, uint16_t count, const rm_system_info_t* sys,
                            const char* want, Member* out) {
	Member only = {};
	int files = 0;
	bool found = false;
	size_t want_len = want ? strlen(want) : 0;
	rm_rom_status_t st = for_each_member(cd, cd_size, count, [&](const Member& m) {
		size_t leaf = leaf_offset(m.name, m.name_len);
		if (want) {
			if (*want == '/') {
				found = m.name_len == want_len - 1 && !memcmp(m.name, want + 1, m.name_len);
				if (found) *out = m;
				return found;
			}
			if (m.name_len - leaf == want_len && !strncasecmp(m.name + leaf, want, want_len)) {
				*out = m;
				found = true;
			}
			return found;
		}
		files++;
		if (files == 1) only = m;
		if (!found && sys && !has_ext(m.name, m.name_len, ".zip")) {
			char tmp[256];
			size_t n = m.name_len < sizeof(tmp) - 1 ? m.name_len : sizeof(tmp) - 1;
			memcpy(tmp, m.name, n);
			tmp[n] = 0;
			if (rm_system_accepts(sys, tmp)) {
				*out = m;
				found = true;
			}
		}
		return false;
	});
	if (st != RM_ROM_OK) return st;
	if (found) return RM_ROM_OK;
	if (!want && files == 1) {
		*out = only;
		return RM_ROM_OK;
	}
	return RM_ROM_ZIP_NO_ROM;
}

rm_rom_status_t inflate_member(FILE* f, long data_off, const Member& m, uint8_t* dst) {
	if (fseek(f, data_off, SEEK_SET) != 0) return RM_ROM_READ_ERROR;
	if (m.method == 0) {
		if (m.csize != m.usize) return RM_ROM_ZIP_CORRUPT;
		return fread(dst, 1, m.usize, f) == m.usize ? RM_ROM_OK : RM_ROM_READ_ERROR;
	}

	tinfl_decompressor* d = (tinfl_decompressor*)fast_alloc(sizeof(tinfl_decompressor));
	uint8_t* in = (uint8_t*)malloc(IN_CHUNK);
	if (!d || !in) {
		free(d);
		free(in);
		return RM_ROM_NO_MEMORY;
	}
	tinfl_init(d);
	rm_rom_status_t st = RM_ROM_ZIP_CORRUPT;
	uint32_t in_left = m.csize;  // compressed bytes still on the card
	size_t in_pos = 0, in_len = 0;
	size_t out_pos = 0;
	for (;;) {
		if (in_pos == in_len && in_left) {
			in_len = in_left < IN_CHUNK ? in_left : IN_CHUNK;
			if (fread(in, 1, in_len, f) != in_len) {
				st = RM_ROM_READ_ERROR;
				break;
			}
			in_left -= (uint32_t)in_len;
			in_pos = 0;
		}
		size_t in_avail = in_len - in_pos;
		size_t out_avail = m.usize - out_pos;
		mz_uint32 flags = TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | (in_left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
		tinfl_status s = tinfl_decompress(d, in + in_pos, &in_avail, dst, dst + out_pos, &out_avail, flags);
		in_pos += in_avail;
		out_pos += out_avail;
		if (s == TINFL_STATUS_DONE) {
			st = out_pos == m.usize ? RM_ROM_OK : RM_ROM_ZIP_CORRUPT;
			break;
		}
		if (s < 0) break;  // corrupt stream
		if (s == TINFL_STATUS_NEEDS_MORE_INPUT && in_pos == in_len && !in_left) break;  // truncated
		if (s == TINFL_STATUS_HAS_MORE_OUTPUT) break;  // more data than the header said
	}
	free(in);
	free(d);
	return st;
}

// Reads the central directory: *cd (malloc'd, the caller frees), its size
// and the number of entries.
rm_rom_status_t read_central_dir(FILE* f, long file_size, uint8_t** cd_out, uint32_t* cd_size_out,
                                 uint16_t* count_out) {
	// End of central directory: in the last 22 + 65535 (max comment) bytes.
	if (file_size < 22) return RM_ROM_ZIP_CORRUPT;
	size_t tail_len = file_size < 22 + 65535 ? (size_t)file_size : 22 + 65535;
	uint8_t* tail = (uint8_t*)malloc(tail_len);
	if (!tail) return RM_ROM_NO_MEMORY;
	if (!read_at(f, file_size - (long)tail_len, tail, tail_len)) {
		free(tail);
		return RM_ROM_READ_ERROR;
	}
	long eocd = -1;
	for (long i = (long)tail_len - 22; i >= 0; i--) {
		if (le32(tail + i) == 0x06054b50) {
			eocd = i;
			break;
		}
	}
	if (eocd < 0) {
		free(tail);
		return RM_ROM_ZIP_CORRUPT;
	}
	uint16_t count = le16(tail + eocd + 10);
	uint32_t cd_size = le32(tail + eocd + 12);
	uint32_t cd_off = le32(tail + eocd + 16);
	free(tail);
	if (count == 0xFFFF || cd_off == 0xFFFFFFFFu || cd_size == 0xFFFFFFFFu) return RM_ROM_ZIP_UNSUPPORTED;
	if ((long)cd_off + (long)cd_size > file_size || cd_size > 4u * 1024 * 1024) return RM_ROM_ZIP_CORRUPT;

	uint8_t* cd = (uint8_t*)malloc(cd_size ? cd_size : 1);
	if (!cd) return RM_ROM_NO_MEMORY;
	if (!read_at(f, cd_off, cd, cd_size)) {
		free(cd);
		return RM_ROM_READ_ERROR;
	}
	*cd_out = cd;
	*cd_size_out = cd_size;
	*count_out = count;
	return RM_ROM_OK;
}

rm_rom_status_t load_zip(FILE* f, long file_size, const rm_system_info_t* sys, const char* want, size_t max_size,
                         rm_rom_t* out) {
	uint8_t* cd = nullptr;
	uint32_t cd_size = 0;
	uint16_t count = 0;
	rm_rom_status_t st = read_central_dir(f, file_size, &cd, &cd_size, &count);
	if (st != RM_ROM_OK) return st;
	Member m = {};
	st = pick_member(cd, cd_size, count, sys, want, &m);
	if (st == RM_ROM_OK) {
		size_t leaf = leaf_offset(m.name, m.name_len);
		set_name(out, m.name + leaf, m.name_len - leaf);
	}
	free(cd);
	if (st != RM_ROM_OK) return st;

	if (m.flags & 1) return RM_ROM_ZIP_UNSUPPORTED;  // encrypted
	if (m.method != 0 && m.method != 8) return RM_ROM_ZIP_UNSUPPORTED;
	if (m.usize == 0xFFFFFFFFu || m.csize == 0xFFFFFFFFu) return RM_ROM_ZIP_UNSUPPORTED;  // Zip64
	if (m.usize == 0) return RM_ROM_EMPTY;
	if (max_size && m.usize > max_size) return RM_ROM_TOO_BIG;

	uint8_t lh[30];
	if (!read_at(f, m.local_off, lh, sizeof(lh))) return RM_ROM_READ_ERROR;
	if (le32(lh) != 0x04034b50) return RM_ROM_ZIP_CORRUPT;
	long data_off = (long)m.local_off + 30 + le16(lh + 26) + le16(lh + 28);
	if (data_off + (long)m.csize > file_size) return RM_ROM_ZIP_CORRUPT;

	uint8_t* dst = rom_alloc(m.usize);
	if (!dst) return RM_ROM_NO_MEMORY;
	st = inflate_member(f, data_off, m, dst);
	if (st == RM_ROM_OK && rm_crc32(0, dst, m.usize) != m.crc) st = RM_ROM_CRC_MISMATCH;
	if (st != RM_ROM_OK) {
		rom_release(dst);
		return st;
	}
	out->data = dst;
	out->size = m.usize;
	out->crc32 = m.crc;
	out->from_zip = true;
	return RM_ROM_OK;
}

}  // namespace


void rm_arena_set(void* buf, size_t cap) {
	g_arena = (uint8_t*)buf;
	g_arena_cap = buf ? cap : 0;
	g_arena_used = 0;
}

void* rm_arena_alloc(size_t n) {
	const size_t align = 128;  // the P4's cache line: safe for the SD card's DMA
	size_t at = (g_arena_used + align - 1) & ~(align - 1);
	if (!g_arena || n == 0 || at + n > g_arena_cap) return nullptr;
	g_arena_used = at + n;
	return g_arena + at;
}

bool rm_arena_owns(const void* p) {
	return g_arena && (const uint8_t*)p >= g_arena && (const uint8_t*)p < g_arena + g_arena_cap;
}

rm_rom_status_t rm_rom_load(const char* path, const rm_system_info_t* sys, size_t max_size, rm_rom_t* out) {
	memset(out, 0, sizeof(*out));
	uint32_t t0 = now_ms();
	FILE* f = fopen(path, "rb");
	if (!f) return RM_ROM_OPEN_FAILED;
	rm_rom_status_t st;
	long size = -1;
	if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
	if (size < 0) {
		st = RM_ROM_READ_ERROR;
	} else if (has_ext(path, strlen(path), ".zip")) {
		st = load_zip(f, size, sys, nullptr, max_size, out);
	} else if (size == 0) {
		st = RM_ROM_EMPTY;
	} else if (max_size && (size_t)size > max_size) {
		st = RM_ROM_TOO_BIG;
	} else {
		uint8_t* buf = rom_alloc((size_t)size);
		if (!buf) {
			st = RM_ROM_NO_MEMORY;
		} else if (!read_at(f, 0, buf, (size_t)size)) {
			rom_release(buf);
			st = RM_ROM_READ_ERROR;
		} else {
			out->data = buf;
			out->size = (size_t)size;
			out->crc32 = rm_crc32(0, buf, (size_t)size);
			const char* b = base_name(path);
			set_name(out, b, strlen(b));
			st = RM_ROM_OK;
		}
	}
	fclose(f);
	if (st != RM_ROM_OK) {
		memset(out, 0, sizeof(*out));
		return st;
	}
	out->load_ms = now_ms() - t0;
	return RM_ROM_OK;
}

rm_rom_status_t rm_rom_load_member(const char* zip_path, const char* member, size_t max_size, rm_rom_t* out) {
	memset(out, 0, sizeof(*out));
	uint32_t t0 = now_ms();
	FILE* f = fopen(zip_path, "rb");
	if (!f) return RM_ROM_OPEN_FAILED;
	long size = -1;
	if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
	rm_rom_status_t st = size < 0 ? RM_ROM_READ_ERROR : load_zip(f, size, nullptr, member, max_size, out);
	fclose(f);
	if (st != RM_ROM_OK) {
		memset(out, 0, sizeof(*out));
		return st;
	}
	out->load_ms = now_ms() - t0;
	return RM_ROM_OK;
}

static rm_rom_status_t list_zip(const char* zip_path, bool paths, void (*fn)(const char* name, void* ctx), void* ctx) {
	FILE* f = fopen(zip_path, "rb");
	if (!f) return RM_ROM_OPEN_FAILED;
	long size = -1;
	if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
	uint8_t* cd = nullptr;
	uint32_t cd_size = 0;
	uint16_t count = 0;
	rm_rom_status_t st = size < 0 ? RM_ROM_READ_ERROR : read_central_dir(f, size, &cd, &cd_size, &count);
	fclose(f);
	if (st != RM_ROM_OK) return st;
	st = for_each_member(cd, cd_size, count, [&](const Member& m) {
		size_t leaf = paths ? 0 : leaf_offset(m.name, m.name_len);
		std::string name = paths ? "/" : "";
		name.append(m.name + leaf, m.name_len - leaf);
		fn(name.c_str(), ctx);
		return false;
	});
	free(cd);
	return st;
}

rm_rom_status_t rm_rom_list_zip(const char* zip_path, void (*fn)(const char* name, void* ctx), void* ctx) {
	return list_zip(zip_path, false, fn, ctx);
}

rm_rom_status_t rm_rom_list_zip_paths(const char* zip_path, void (*fn)(const char* path, void* ctx), void* ctx) {
	return list_zip(zip_path, true, fn, ctx);
}

// Where the packed data of a gzip file begins, or 0 if its header is damaged.
static size_t gzip_data(const uint8_t* p, size_t n) {
	enum { HEADER_CRC = 2, EXTRA = 4, NAME = 8, COMMENT = 16, RESERVED = 0xe0 };
	if (n < 18 || p[2] != 8 || (p[3] & RESERVED)) return 0;
	const size_t end = n - 8;  // the CRC-32 and the size are behind the data
	size_t at = 10;
	if (p[3] & EXTRA) {
		if (at + 2 > end) return 0;
		at += 2 + (size_t)le16(p + at);
	}
	for (const int text : {NAME, COMMENT}) {
		if (!(p[3] & text)) continue;
		while (at < end && p[at]) at++;
		at++;
	}
	if (p[3] & HEADER_CRC) at += 2;
	return at < end ? at : 0;
}

rm_rom_status_t rm_rom_gunzip(rm_rom_t* rom, size_t max_size) {
	const uint8_t* p = rom->data;
	const size_t n = rom->size;
	if (n < 2 || p[0] != 0x1f || p[1] != 0x8b) return RM_ROM_OK;
	rm_rom_status_t st = RM_ROM_ZIP_CORRUPT;
	uint8_t* dst = nullptr;
	if (const size_t at = gzip_data(p, n)) {
		const uint32_t crc = le32(p + n - 8), size = le32(p + n - 4);
		if (size == 0) {
			st = RM_ROM_EMPTY;
		} else if (max_size && size > max_size) {
			st = RM_ROM_TOO_BIG;
		} else {
			dst = rom_alloc(size);
			tinfl_decompressor* d = (tinfl_decompressor*)fast_alloc(sizeof(tinfl_decompressor));
			if (!dst || !d) {
				st = RM_ROM_NO_MEMORY;
			} else {
				tinfl_init(d);
				size_t in = n - 8 - at, out = size;
				const tinfl_status s =
				    tinfl_decompress(d, p + at, &in, dst, dst, &out, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
				if (s == TINFL_STATUS_DONE && out == size)
					st = rm_crc32(0, dst, size) == crc ? RM_ROM_OK : RM_ROM_CRC_MISMATCH;
			}
			free(d);
			if (st == RM_ROM_OK) {
				rom_release(rom->data);
				rom->data = dst;
				rom->size = size;
				rom->crc32 = crc;
				return RM_ROM_OK;
			}
		}
	}
	if (dst) rom_release(dst);
	rm_rom_free(rom);
	return st;
}

void rm_rom_free(rm_rom_t* rom) {
	if (!rom) return;
	rom_release(rom->data);
	memset(rom, 0, sizeof(*rom));
}

const char* rm_rom_status_str(rm_rom_status_t s) {
	switch (s) {
		case RM_ROM_OK: return "OK";
		case RM_ROM_OPEN_FAILED: return "can't open the file";
		case RM_ROM_READ_ERROR: return "read error";
		case RM_ROM_TOO_BIG: return "too big for this system";
		case RM_ROM_NO_MEMORY: return "out of memory";
		case RM_ROM_EMPTY: return "empty file";
		case RM_ROM_ZIP_NO_ROM: return "no ROM for this system in the zip";
		case RM_ROM_ZIP_UNSUPPORTED: return "zip is encrypted, Zip64 or uses an unsupported method";
		case RM_ROM_ZIP_CORRUPT: return "the packed file is damaged";
		case RM_ROM_CRC_MISMATCH: return "CRC mismatch (damaged file)";
	}
	return "unknown error";
}

uint32_t rm_crc32(uint32_t crc, const void* buf, size_t n) {
	struct Table {
		uint32_t t[256];
		Table() {
			for (uint32_t i = 0; i < 256; i++) {
				uint32_t c = i;
				for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
				t[i] = c;
			}
		}
	};
	static const Table table;  // built once, thread-safe (C++11 static init)
	const uint8_t* p = (const uint8_t*)buf;
	crc = ~crc;
	while (n--) crc = table.t[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
	return ~crc;
}
