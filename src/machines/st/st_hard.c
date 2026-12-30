// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "machines/st/st_hard.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include "machines/st/st.h"

// 60 MB. Older TOS versions want two sectors in a cluster and count sectors and
// clusters with a sign, so the sectors have to be larger than a floppy's.
enum {
	SECTOR = 2048,
	SECTORS = 30720,
	FAT_SECTORS = 16,
	ROOT_SECTORS = 8,  // 512 entries
	DATA = 1 + 2 * FAT_SECTORS + ROOT_SECTORS,
	CLUSTERS = (SECTORS - DATA) / 2,
	CHUNK = 4 * SECTOR,
	BUFFERS = 4,  // of TOS: two for the FAT, two for directories and data
	BUFFER_LIST_ENTRY = 20,
	DRIVE_C = 2,
};
#define SIZE ((off_t)SECTORS * SECTOR)

#define PORT 0xfa0000u   // the cartridge port
#define CALLS 0xfb0000u  // reading here from the driver calls a function
#define HI(x) (uint16_t)((x) >> 16)
#define LO(x) (uint16_t)(x)
#define LONG(x) HI(x), LO(x)

enum { INIT = 0x28, RW = 0x46, GETBPB = 0x5e, MEDIACH = 0x76, BPB = 0x8e };
enum { CALL_INSTALL = 0x00, CALL_RW = 0x10, CALL_BPB = 0x20, CALL_MEDIACH = 0x30, OLD = 4 };

// For drive C (the argument at n(sp)) the function here, else TOS's own
#define HOOK(n, call)                                                   \
	0x0c6f, DRIVE_C, (n),                    /* cmpi.w  #2,n(sp)     */ \
	0x6608,                                  /* bne.s   other        */ \
	0x2039, LONG(CALLS + (call)),            /* move.l  call,d0      */ \
	0x4e75,                                  /* rts                  */ \
	0x2f39, LONG(CALLS + (call) + OLD),      /* other: move.l old,-(sp) */ \
	0x4e75                                   /* rts                  */

static const uint16_t CARTRIDGE[] = {
	0xabcd, 0xef42,                          // a cartridge with programs
	0, 0,                                    // there is no other one
	LONG(0x08000000 | PORT | INIT),          // to run before TOS starts from a disk
	0, 0, 0, 0, 0, 0,                        // nothing to start later; time, date, size
	'H' << 8 | 'D', '.' << 8 | 'P', 'R' << 8 | 'G', 0, 0, 0, 0, 0,
	// INIT
	0x48e7, 0xfffe,                          // movem.l d0-a6,-(sp)
	0x2f3c, LONG(BUFFERS * (SECTOR + BUFFER_LIST_ENTRY)),  // move.l #size,-(sp)
	0x3f3c, 0x0048,                          // move.w  #$48,-(sp)   Malloc
	0x4e41,                                  // trap    #1
	0x5c8f,                                  // addq.l  #6,sp
	0x2039, LONG(CALLS + CALL_INSTALL),      // move.l  install,d0
	0x4cdf, 0x7fff,                          // movem.l (sp)+,d0-a6
	0x4e75,                                  // rts
	HOOK(14, CALL_RW),
	HOOK(4, CALL_BPB),
	HOOK(4, CALL_MEDIACH),
	// BPB: how TOS wants to know the disk's layout
	SECTOR, 2, 2 * SECTOR, ROOT_SECTORS, FAT_SECTORS, 1 + FAT_SECTORS, DATA, CLUSTERS, 1,
};
_Static_assert(sizeof(CARTRIDGE) == BPB + 18, "the addresses in the cartridge");

static int g_fd = -1;
static uint8_t* g_head;   // boot sector, FATs and root directory: they are read all the time
static uint8_t* g_chunk;  // what goes to and from the card
static bool g_dirty, g_changed;
static uint32_t g_old[3];  // getbpb, rw, mediach
static uint32_t g_result;
// For the log: how long the game had to wait
static unsigned g_kb, g_ms, g_longest;

static uint32_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

// ---- The file -----------------------------------------------------------------------

static bool transfer(off_t at, void* data, size_t n, bool write_it) {
	if (lseek(g_fd, at, SEEK_SET) != at) return false;
	const ssize_t done = write_it ? write(g_fd, data, n) : read(g_fd, data, n);
	return done == (ssize_t)n;
}

// The start of an empty disk. PCs can read it as well.
static void format(uint8_t* p) {
	static const uint8_t BOOT[] = {0xeb, 0x3c, 0x90, 'R', 'e', 't', 'r', 'o', 0, 0, 0, SECTOR & 0xff, SECTOR >> 8, 2, 1, 0, 2,
	                               0, 2, SECTORS & 0xff, SECTORS >> 8, 0xf8, FAT_SECTORS, 0, 32, 0, 16, 0};
	memset(p, 0, DATA * SECTOR);
	memcpy(p, BOOT, sizeof(BOOT));
	p[0x24] = 0x80;
	p[0x26] = 0x29;
	const uint32_t serial = (uint32_t)time(NULL);
	memcpy(p + 0x27, &serial, 4);
	memcpy(p + 0x2b, "HARD DISK  FAT16   ", 19);
	p[510] = 0x55;
	p[511] = 0xaa;
	for (int i = 0; i < 2; i++) {
		uint8_t* const fat = p + (1 + i * FAT_SECTORS) * SECTOR;
		fat[0] = 0xf8;
		fat[1] = fat[2] = fat[3] = 0xff;
	}
}

// Under another name first, so that half a disk never counts as one
static const char* create(const char* path) {
	char tmp[300];
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return "its name is too long";
	g_fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (g_fd < 0) return "it can't be written";
	format(g_head);
	bool ok = true;
	for (size_t at = 0; ok && at < DATA * SECTOR; at += SECTOR) {
		memcpy(g_chunk, g_head + at, SECTOR);
		ok = transfer((off_t)at, g_chunk, SECTOR, true);
	}
	memset(g_chunk, 0, SECTOR);
	// The rest is only set aside: nothing reads a sector that wasn't written
	ok = ok && transfer(SIZE - SECTOR, g_chunk, SECTOR, true);
	ok = close(g_fd) == 0 && ok;
	g_fd = -1;
	struct stat st;
	ok = ok && !stat(tmp, &st) && st.st_size == SIZE && !rename(tmp, path);
	if (!ok) remove(tmp);
	return ok ? NULL : "no room for it on the card: it takes 60 MB";
}

const char* st_hard_open(const char* path) {
	st_hard_close();
	g_head = malloc(DATA * SECTOR);
#ifdef ESP_PLATFORM  // the card's driver copies one sector at a time if it can't reach the memory itself
	g_chunk = heap_caps_aligned_alloc(64, CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
#else
	g_chunk = malloc(CHUNK);
#endif
	const char* wrong = NULL;
	struct stat st;
	if (!g_head || !g_chunk) wrong = "out of memory";
	else if (stat(path, &st) && errno == ENOENT) wrong = create(path);  // only if it surely isn't there
	if (!wrong) {
		g_fd = open(path, O_RDWR);
		if (g_fd < 0 || fstat(g_fd, &st)) wrong = "it can't be opened";
		else if (st.st_size != SIZE) wrong = "it isn't one that was made here";
	}
	for (size_t at = 0; !wrong && at < DATA * SECTOR; at += SECTOR) {
		if (transfer((off_t)at, g_chunk, SECTOR, false)) memcpy(g_head + at, g_chunk, SECTOR);
		else wrong = "it can't be read";
	}
	if (!wrong) {  // the layout has to be the one that TOS is told
		uint8_t* const own = malloc(DATA * SECTOR);
		if (own) format(own);
		if (!own || memcmp(own + 11, g_head + 11, 17)) wrong = "it isn't one that was made here";
		free(own);
	}
	if (wrong) st_hard_close();
	return wrong;
}

void st_hard_close(void) {
	st_hard_sync();
	if (g_fd >= 0) close(g_fd);
	g_fd = -1;
	free(g_head);
#ifdef ESP_PLATFORM
	heap_caps_free(g_chunk);
#else
	free(g_chunk);
#endif
	g_head = g_chunk = NULL;
}

bool st_hard_on(void) {
	return g_fd >= 0;
}

bool st_hard_sync(void) {
	if (g_kb) printf("st: hard disk: %u KB in %u ms, the longest access %u ms\n", g_kb, g_ms, g_longest);
	g_kb = g_ms = g_longest = 0;
	if (g_fd < 0 || !g_dirty) return false;
	if (fsync(g_fd)) return printf("st: couldn't write the hard disk\n"), false;  // again next time
	g_dirty = false;
	return true;
}

// ---- What the driver calls --------------------------------------------------------------

static uint32_t peek(uint32_t a, int bytes) {
	uint32_t v = 0;
	for (; bytes; bytes--, a++) v = v << 8 | (a < st_ram_size ? ((const uint8_t*)st_ram)[a ^ 1] : 0);
	return v;
}

static void poke(uint32_t a, int bytes, uint32_t v) {
	for (; bytes; a++)
		if (bytes--, a < st_ram_size) ((uint8_t*)st_ram)[a ^ 1] = (uint8_t)(v >> (8 * bytes));
}

// Puts the driver's functions in front of TOS's. The memory at `m` becomes TOS's
// buffers, since its own ones only hold a floppy's sector.
static void install(uint32_t m) {
	static const uint16_t VECTORS[3] = {0x472, 0x476, 0x47e}, HOOKS[3] = {GETBPB, RW, MEDIACH};
	m &= 0xffffff;
	if (!m || m >= st_ram_size || st_ram_size - m < BUFFERS * (SECTOR + BUFFER_LIST_ENTRY)) return;
	for (int i = 0; i < 3; i++) {
		const uint32_t old = peek(VECTORS[i], 4);
		if (old != (PORT | HOOKS[i])) g_old[i] = old;
		poke(VECTORS[i], 4, PORT | HOOKS[i]);
	}
	for (int i = 0; i < BUFFERS; i++) {
		const uint32_t entry = m + (uint32_t)i * BUFFER_LIST_ENTRY;
		for (int k = 0; k < BUFFER_LIST_ENTRY; k += 4) poke(entry + (uint32_t)k, 4, 0);
		if (i % 2 == 0) {
			poke(entry, 4, entry + BUFFER_LIST_ENTRY);
			poke(0x4b2 + (uint32_t)i * 2, 4, entry);
		}
		poke(entry + 4, 2, 0xffff);  // empty
		poke(entry + 16, 4, m + BUFFERS * BUFFER_LIST_ENTRY + (uint32_t)i * SECTOR);
	}
	poke(0x4c2, 4, peek(0x4c2, 4) | 1u << DRIVE_C);
	g_changed = false;
}

static void swap_bytes(uint8_t* to, const uint8_t* from, uint32_t a, size_t n, bool to_ram) {
	if (!(a & 1)) {
		const uint16_t* const f = (const uint16_t*)(to_ram ? from : from + a);
		uint16_t* const t = (uint16_t*)(to_ram ? to + a : to);
		for (size_t i = 0; i < n / 2; i++) t[i] = __builtin_bswap16(f[i]);
	} else if (to_ram) {
		for (size_t i = 0; i < n; i++) to[(a + i) ^ 1] = from[i];
	} else {
		for (size_t i = 0; i < n; i++) to[i] = from[(a + i) ^ 1];
	}
}

// BIOS Rwabs: flag (bit 0: write), buffer, number of sectors, the first one, drive
static int32_t rw(uint32_t args) {
	const bool writes = peek(args, 2) & 1;
	uint32_t a = peek(args + 2, 4) & 0xffffff;
	uint32_t count = peek(args + 6, 2), sector = peek(args + 8, 2);
	if (g_fd < 0) return -2;  // not ready
	if (sector + count > SECTORS) return -8;  // no such sector
	const uint32_t size = count * SECTOR;
	const uint8_t* from_memory = (const uint8_t*)st_ram;
	if (writes && a - st_rom_base < st_rom_size && st_rom_size - (a - st_rom_base) >= size) {
		a -= st_rom_base;  // a program may well save a part of the ROM
		from_memory = (const uint8_t*)st_rom;
	} else if (a < 8 || a > st_ram_size || st_ram_size - a < size) {
		return writes ? -10 : -11;
	}
	const uint32_t from = now_ms();
	bool ok = true;
	while (ok && count) {
		uint32_t n = count < CHUNK / SECTOR ? count : CHUNK / SECTOR;
		const bool head = sector < DATA;
		if (head && n > DATA - sector) n = DATA - sector;
		const size_t bytes = n * SECTOR;
		const off_t at = (off_t)sector * SECTOR;
		if (writes) {
			swap_bytes(g_chunk, from_memory, a, bytes, false);
			g_dirty = true;
			ok = transfer(at, g_chunk, bytes, true);
			if (ok && head) memcpy(g_head + at, g_chunk, bytes);
		} else {
			ok = head || transfer(at, g_chunk, bytes, false);
			if (ok) swap_bytes((uint8_t*)st_ram, head ? g_head + at : g_chunk, a, bytes, true);
		}
		a += (uint32_t)bytes;
		sector += n;
		count -= n;
	}
	const unsigned took = now_ms() - from;
	g_kb += size / 1024;
	g_ms += took;
	if (took > g_longest) g_longest = took;
	return ok ? 0 : writes ? -10 : -11;
}

static uint32_t call(uint32_t what, uint32_t sp) {
	switch (what) {
	case CALL_INSTALL: install(st_cpu_d0()); return 0;
	case CALL_RW: return (uint32_t)rw(sp + 4);
	case CALL_BPB: g_changed = false; return g_fd < 0 ? 0 : PORT | BPB;
	case CALL_MEDIACH: return g_changed ? 2 : 0;
	case CALL_BPB + OLD: return g_old[0];
	case CALL_RW + OLD: return g_old[1];
	case CALL_MEDIACH + OLD: return g_old[2];
	default: return 0xffffffff;
	}
}

uint16_t st_hard_cartridge(uint32_t a, uint32_t pc, uint32_t sp) {
	if (g_fd < 0) return 0xffff;
	// Once the driver is in, the desktop needn't show the cartridge. TOS sets its
	// vectors anew at every start, before it looks here.
	if (a == PORT && peek(0x472, 4) == (PORT | GETBPB)) return 0xffff;
	if (a - PORT < sizeof(CARTRIDGE)) return CARTRIDGE[(a - PORT) / 2];
	// Only for the driver: a program that looks at the port must not write to the disk
	if (a < CALLS || a >= CALLS + 0x40 || (pc & 0xffffff) - PORT > sizeof(CARTRIDGE)) return 0xffff;
	if (!(a & 2)) g_result = call(a - CALLS, sp & 0xffffff);
	return a & 2 ? LO(g_result) : HI(g_result);
}

st_hard_t st_hard_state(void) {
	return (st_hard_t){g_fd >= 0, {g_old[0], g_old[1], g_old[2]}};
}

void st_hard_set_state(const st_hard_t* s) {
	memcpy(g_old, s->old, sizeof(g_old));
	g_changed = true;
}
