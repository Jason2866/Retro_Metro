// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "machines/amiga/am_hard.h"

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

#include "machines/amiga/am.h"

// A new disk has the "old" file system, the only one in Kickstart 1.3, and as many
// blocks as that can manage: 25 blocks with the map of the free ones.
enum {
	BLOCK = 512,
	TRACK = 32,     // blocks; a cylinder has one track, as other emulators assume for a .hdf
	RESERVED = 2,
	NEW_BLOCKS = 3160 * TRACK,
	MAP_BITS = 127 * 32,
	MAPS = (NEW_BLOCKS - RESERVED + MAP_BITS - 1) / MAP_BITS,
	ROOT = NEW_BLOCKS / 2,
	WINDOW = 16 * 1024,
	WINDOWS = 8,
};
_Static_assert(MAPS <= 25, "the root block has room for 25");

static int g_fd = -1;
static uint32_t g_blocks;
static char g_kind[4];       // the file system, 'D' 'O' 'S' and a number
static bool g_written;       // since the last fsync
static bool g_used;
static uint32_t g_base;      // where the board is; 0: Kickstart hasn't found it yet
static unsigned g_base_low;  // the first half of that
static bool g_frozen;        // see am_hard_set_state()

// A change of the disk after a state was saved, or in another session, gets it a new
// number. It is in the second block, which the file system doesn't use.
static const char STAMP[8] = {'R', 'e', 't', 'r', 'o', 'H', 'D', '1'};
static uint32_t g_stamp;
static bool g_stampable, g_stamped;

// For the log: how long the game had to wait
static unsigned g_kb, g_ms, g_longest;

static uint32_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

// ---- The file -----------------------------------------------------------------------

// AmigaDOS reads and writes single blocks. The card is much faster with many of them.
static struct {
	uint8_t* data;
	uint32_t number;  // of the window in the file; NONE: empty
	uint32_t from, to;  // bytes that aren't on the card yet
	uint32_t last;      // use
} g_window[WINDOWS];
enum { NONE = 0xffffffff };
static uint32_t g_clock;

static bool transfer(off_t at, void* data, size_t n, bool write_it) {
	if (lseek(g_fd, at, SEEK_SET) != at) return false;
	const ssize_t done = write_it ? write(g_fd, data, n) : read(g_fd, data, n);
	return done == (ssize_t)n;
}

static bool flush(int i) {
	if (g_window[i].to <= g_window[i].from) return true;
	if (!transfer((off_t)g_window[i].number * WINDOW + g_window[i].from, g_window[i].data + g_window[i].from,
	              g_window[i].to - g_window[i].from, true))
		return printf("amiga: couldn't write the hard disk\n"), false;
	g_window[i].from = g_window[i].to = 0;
	g_written = true;
	return true;
}

static bool flush_all(void) {
	bool ok = true;
	for (int i = 0; i < WINDOWS; i++) ok = flush(i) && ok;
	return ok;
}

// The window with this block, or -1
static int window(uint32_t block) {
	const uint32_t number = block / (WINDOW / BLOCK);
	int oldest = 0;
	for (int i = 0; i < WINDOWS; i++) {
		if (g_window[i].number == number) return g_window[i].last = ++g_clock, i;
		if (g_window[i].last < g_window[oldest].last) oldest = i;
	}
	if (!flush(oldest)) return -1;
	g_window[oldest].number = NONE;
	const uint32_t left = g_blocks * BLOCK - number * WINDOW;
	if (!transfer((off_t)number * WINDOW, g_window[oldest].data, left < WINDOW ? left : WINDOW, false)) return -1;
	g_window[oldest].number = number;
	g_window[oldest].last = ++g_clock;
	return oldest;
}

static uint8_t* block_data(int w, uint32_t block) {
	return g_window[w].data + block % (WINDOW / BLOCK) * BLOCK;
}

static void changed(int w, uint32_t block, uint32_t count) {
	const uint32_t from = block % (WINDOW / BLOCK) * BLOCK, to = from + count * BLOCK;
	if (g_window[w].to <= g_window[w].from) g_window[w].from = from, g_window[w].to = to;
	if (from < g_window[w].from) g_window[w].from = from;
	if (to > g_window[w].to) g_window[w].to = to;
}

static bool new_stamp(void) {
	if (g_stamped || !g_stampable) return true;
	const int w = window(1);
	if (w < 0) return false;
	uint8_t* const p = block_data(w, 1);
	g_stamp = (g_stamp + 1) * 2654435761u ^ now_ms() ^ (uint32_t)time(NULL) << 8;
	memcpy(p, STAMP, sizeof(STAMP));
	memcpy(p + sizeof(STAMP), &g_stamp, 4);
	changed(w, 1, 1);
	// At once: what follows may get to the card before this
	return g_stamped = flush(w);
}

static void put32(uint8_t* p, uint32_t v) {
	for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i));
}

static uint32_t sum(const uint8_t* p) {  // that all of a block's numbers add up to 0
	uint32_t s = 0;
	for (int i = 0; i < BLOCK; i += 4) s -= (uint32_t)p[i] << 24 | (uint32_t)p[i + 1] << 16 | (uint32_t)p[i + 2] << 8 | p[i + 3];
	return s;
}

// Under another name first, so that half a disk never counts as one
static const char* create(const char* path) {
	char tmp[300];
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return "its name is too long";
	for (char* p = tmp + 1; (p = strchr(p, '/')); *p++ = '/') {
		*p = 0;
		mkdir(tmp, 0755);
	}
	g_fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (g_fd < 0) return "it can't be written";
	uint8_t* const p = g_window[0].data;  // not in use yet
	memset(p, 0, WINDOW);
	memcpy(p, "DOS", 3);
	bool ok = transfer(0, p, RESERVED * BLOCK, true);
	memset(p, 0, WINDOW);
	put32(p, 2);
	put32(p + 12, 72);           // entries for files
	put32(p + 312, 0xffffffff);  // the map of the free blocks is valid
	for (uint32_t i = 0; i < MAPS; i++) put32(p + 316 + i * 4, ROOT + 1 + i);
	memcpy(p + 432, "\x08Harddisk", 9);
	put32(p + 508, 1);
	put32(p + 20, sum(p));
	for (uint32_t i = 0; i < MAPS; i++) {
		uint8_t* const map = p + (1 + i) * BLOCK;
		for (uint32_t k = 0; k < MAP_BITS; k++) {
			const uint32_t b = RESERVED + i * MAP_BITS + k;
			// In big-endian numbers of 32 bits, the lowest first
			if (b < NEW_BLOCKS && (b < ROOT || b > ROOT + MAPS)) map[4 + k / 32 * 4 + 3 - k % 32 / 8] |= 1 << k % 8;
		}
		put32(map, sum(map));
	}
	ok = ok && transfer((off_t)ROOT * BLOCK, p, (1 + MAPS) * BLOCK, true);
	memset(p, 0, BLOCK);
	// The rest is only set aside: AmigaDOS doesn't read a block that wasn't written
	ok = ok && transfer((off_t)(NEW_BLOCKS - 1) * BLOCK, p, BLOCK, true);
	ok = close(g_fd) == 0 && ok;
	g_fd = -1;
	struct stat st;
	ok = ok && !stat(tmp, &st) && st.st_size == (off_t)NEW_BLOCKS * BLOCK && !rename(tmp, path);
	if (!ok) remove(tmp);
	return ok ? NULL : "no room for it on the card: it takes 50 MB";
}
_Static_assert((1 + MAPS) * BLOCK <= WINDOW, "create() puts them together there");

const char* am_hard_open(const char* path) {
	am_hard_close();
	const char* wrong = NULL;
	struct stat st;
	for (int i = 0; i < WINDOWS; i++) {
#ifdef ESP_PLATFORM  // a line of the cache, so that the card reaches it in PSRAM
		g_window[i].data = heap_caps_aligned_alloc(128, WINDOW, MALLOC_CAP_SPIRAM);
#else
		g_window[i].data = malloc(WINDOW);
#endif
		g_window[i].number = NONE;
		g_window[i].from = g_window[i].to = g_window[i].last = 0;
		if (!g_window[i].data) wrong = "out of memory";
	}
	if (!wrong && stat(path, &st) && errno == ENOENT) wrong = create(path);  // only if it surely isn't there
	if (!wrong) {
		g_fd = open(path, O_RDWR);
		if (g_fd < 0 || fstat(g_fd, &st)) wrong = "it can't be opened";
		else if (st.st_size < 64 * TRACK * BLOCK || st.st_size > 0x7fffffff || st.st_size % BLOCK) wrong = "its size isn't a hard disk's";
	}
	if (!wrong) {
		g_blocks = (uint32_t)(st.st_size / BLOCK) / TRACK * TRACK;
		const int w = window(0);
		if (w < 0) {
			wrong = "it can't be read";
		} else {
			// One that begins with a partition table ("RDSK") would need it read here
			const uint8_t *const p = block_data(w, 0), *const second = block_data(w, 1);
			if (memcmp(p, "DOS", 3) || p[3] > 7) wrong = "it has no Amiga file system at its start";
			memcpy(g_kind, p, 4);
			g_stampable = !memcmp(second, STAMP, sizeof(STAMP));
			g_stamp = 0;
			if (g_stampable) memcpy(&g_stamp, second + sizeof(STAMP), 4);
			bool empty = true;
			for (int i = 0; i < BLOCK; i++) empty = empty && !second[i];
			g_stampable = g_stampable || empty;
		}
	}
	g_written = g_stamped = g_frozen = g_used = false;
	g_base = 0;
	if (wrong) am_hard_close();
	return wrong;
}

void am_hard_close(void) {
	// The last chance for what the Amiga believes is written
	for (int i = 0; i < 3 && g_fd >= 0 && !flush_all(); i++) {}
	am_hard_sync();
	if (g_fd >= 0) close(g_fd);
	g_fd = -1;
	g_base = 0;
	for (int i = 0; i < WINDOWS; i++) {
#ifdef ESP_PLATFORM
		heap_caps_free(g_window[i].data);
#else
		free(g_window[i].data);
#endif
		g_window[i].data = NULL;
	}
}

bool am_hard_on(void) {
	return g_fd >= 0;
}

static uint32_t get32(const uint8_t* p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static unsigned upper(unsigned c) {
	return c >= 'a' && c <= 'z' ? c - 32 : c;
}

// The block of a file or folder in the one whose block is `in`, or 0
static uint32_t find(uint32_t in, const char* name) {
	const unsigned n = (unsigned)strlen(name);
	unsigned hash = n;
	for (unsigned i = 0; i < n; i++) hash = (hash * 13 + upper((uint8_t)name[i])) & 0x7ff;
	uint32_t at = 24 + hash % 72 * 4;
	for (int i = 0; i < 1000; i++) {  // a damaged disk may have a ring
		const int w = window(in);
		if (w < 0) return 0;
		in = get32(block_data(w, in) + at);
		if (in < RESERVED || in >= g_blocks) return 0;
		const int v = window(in);
		if (v < 0) return 0;
		const uint8_t* const p = block_data(v, in) + 432;
		unsigned same = 0;
		while (*p == n && same < n && upper(p[1 + same]) == upper((uint8_t)name[same])) same++;
		if (same == n) return in;
		at = 496;  // the next with this hash
	}
	return 0;
}

bool am_hard_has_system(void) {
	const uint32_t s = g_fd < 0 ? 0 : find(g_blocks / 2, "S");
	return s && find(s, "Startup-Sequence");
}

bool am_hard_used(void) {
	const bool used = g_used;
	g_used = false;
	return used;
}

bool am_hard_sync(void) {
	if (g_fd < 0) return false;
	const bool ok = flush_all();
	if (g_kb) printf("amiga: hard disk: %u KB in %u ms, the longest access %u ms\n", g_kb, g_ms, g_longest);
	g_kb = g_ms = g_longest = 0;
	if (!ok || !g_written) return false;
	if (fsync(g_fd)) return printf("amiga: couldn't write the hard disk\n"), false;  // again next time
	g_written = false;
	return true;
}

// ---- The board ----------------------------------------------------------------------

// What is where on it. Kickstart copies the part from DIAG to INIT into its memory and
// calls it there; the rest runs on the board.
enum {
	DIAG = 0x80,
	INIT = DIAG + 52,
	OPEN = INIT + 84,
	CLOSE = OPEN + 14,
	NOTHING = CLOSE + 8,
	BEGIN_IO = NOTHING + 4,
	DEVICE_NAME = BEGIN_IO + 22,
	DOS_NAME = DEVICE_NAME + 14,
	END = DOS_NAME + 4,
	CALL_INSTALL = 0x4000,  // reading here from the driver calls a function
	CALL_IO = 0x4004,
};
// In the memory that the driver gets from Kickstart
enum { VECTORS = 36, DEVICE = VECTORS, BOOT_NODE = 72, PACKET = 92, MEMORY = 192 };

#define FROM(target, at) (uint16_t)((target) - (at))  // to an address from the word at `at`

static const uint16_t ROM[] = {
	// DIAG: a struct DiagArea: 16 bits wide, to be called when the board is found
	0x9000, INIT - DIAG, 14, 18, 0, 0, 0,
	0x4ee8, INIT,                            // jmp     INIT(a0)       a0: the board
	// To start from this disk: dos.library does it
	0x43fa, 20,                              // lea     name(pc),a1
	0x4eae, 0xffa0,                          // jsr     FindResident(a6)
	0x4a80,                                  // tst.l   d0
	0x6708,                                  // beq.s   end
	0x2040,                                  // movea.l d0,a0
	0x2068, 0x0016,                          // movea.l RT_INIT(a0),a0
	0x4e90,                                  // jsr     (a0)
	0x4e75,                                  // end: rts
	'd' << 8 | 'o', 's' << 8 | '.', 'l' << 8 | 'i', 'b' << 8 | 'r', 'a' << 8 | 'r', 'y' << 8,
	// INIT: a3 struct ConfigDev, a5 expansion.library, a6 exec.library
	0x48e7, 0x3f3e,                          // movem.l d2-d7/a2-a6,-(sp)
	0x203c, 0, MEMORY,                       // move.l  #MEMORY,d0
	0x223c, 1, 1,                            // move.l  #MEMF_PUBLIC|MEMF_CLEAR,d1
	0x4eae, 0xff3a,                          // jsr     AllocMem(a6)
	0x4a80,                                  // tst.l   d0
	0x6734,                                  // beq.s   fail
	0x2840,                                  // movea.l d0,a4
	0x323a, FROM(CALL_INSTALL, INIT + 28),   // move.w  install(pc),d1
	0x43ec, DEVICE,                          // lea     DEVICE(a4),a1
	0x4eae, 0xfe50,                          // jsr     AddDevice(a6)
	0x41ec, PACKET,                          // lea     PACKET(a4),a0
	0x244e,                                  // movea.l a6,a2
	0x2c4d,                                  // movea.l a5,a6
	0x4eae, 0xff70,                          // jsr     MakeDosNode(a6)
	0x2c4a,                                  // movea.l a2,a6
	0x4a80,                                  // tst.l   d0
	0x6714,                                  // beq.s   fail
	0x2940, BOOT_NODE + 16,                  // move.l  d0,BOOT_NODE+bn_DeviceNode(a4)
	0x41ed, 0x004a,                          // lea     eb_MountList(a5),a0
	0x43ec, BOOT_NODE,                       // lea     BOOT_NODE(a4),a1
	0x4eae, 0xfef2,                          // jsr     Enqueue(a6)
	0x7001,                                  // moveq   #1,d0
	0x6002,                                  // bra.s   out
	0x7000,                                  // fail: moveq #0,d0
	0x4cdf, 0x7cfc,                          // out: movem.l (sp)+,d2-d7/a2-a6
	0x4e75,                                  // rts
	// OPEN: a1 the request, a6 the device
	0x526e, 0x0020,                          // addq.w  #1,lib_OpenCnt(a6)
	0x234e, 0x0018,                          // move.l  a6,io_Unit(a1)
	0x4229, 0x001f,                          // clr.b   io_Error(a1)
	0x4e75,                                  // rts
	// CLOSE
	0x536e, 0x0020,                          // subq.w  #1,lib_OpenCnt(a6)
	0x7000,                                  // moveq   #0,d0
	0x4e75,                                  // rts
	// NOTHING
	0x7000,                                  // moveq   #0,d0
	0x4e75,                                  // rts
	// BEGIN_IO: a1 the request
	0x303a, FROM(CALL_IO, BEGIN_IO + 2),     // move.w  io(pc),d0
	0x4a40,                                  // tst.w   d0
	0x670c,                                  // beq.s   done
	0x2f0e,                                  // move.l  a6,-(sp)
	0x2c78, 0x0004,                          // movea.l 4.w,a6
	0x4eae, 0xfe86,                          // jsr     ReplyMsg(a6)
	0x2c5f,                                  // movea.l (sp)+,a6
	0x4e75,                                  // done: rts
	'r' << 8 | 'e', 't' << 8 | 'r', 'o' << 8 | '.', 'd' << 8 | 'e', 'v' << 8 | 'i', 'c' << 8 | 'e', 0,
	'D' << 8 | 'H', '0' << 8,
};
_Static_assert(sizeof(ROM) == END - DIAG, "the addresses on the board");

// The Amiga's memory. A program's buffer may be anywhere in it.
static uint16_t* memory(uint32_t a, uint32_t n) {
	a &= 0xffffff;
	if (a < 0x80000 && n <= 0x80000 - a) return am_chip + a / 2;
	if (a >= 0xc00000 && a - 0xc00000 < am_slow_size && n <= am_slow_size - (a - 0xc00000)) return am_slow + (a - 0xc00000) / 2;
	const uint32_t f = a - am_fast_base;
	if (f < am_fast_size && n <= am_fast_size - f) return am_fast + f / 2;
	return NULL;
}

static uint32_t peek(uint32_t a, int bytes) {
	uint32_t v = 0;
	for (; bytes; bytes--, a++) {
		const uint16_t* const p = memory(a, 1);
		v = v << 8 | (p ? (a & 1 ? *p & 0xff : *p >> 8) : 0);
	}
	return v;
}

static void poke(uint32_t a, int bytes, uint32_t v) {
	for (; bytes; a++) {
		uint16_t* const p = memory(a, 1);
		const unsigned b = v >> (8 * --bytes) & 0xff;
		if (p) *p = (uint16_t)(a & 1 ? (*p & 0xff00) | b : (*p & 0xff) | b << 8);
	}
}

static void install(uint32_t m, uint32_t config_device) {
	if (!memory(m, MEMORY)) return;
	static const uint16_t FUNCTIONS[6] = {NOTHING, BEGIN_IO, NOTHING, NOTHING, CLOSE, OPEN};  // from AbortIO on
	for (uint32_t i = 0; i < 6; i++) {
		poke(m + i * 6, 2, 0x4ef9);  // jmp
		poke(m + i * 6 + 2, 4, g_base + FUNCTIONS[i]);
	}
	const uint32_t d = m + DEVICE, name = g_base + DEVICE_NAME;
	poke(d + 8, 1, 3);  // NT_DEVICE
	poke(d + 10, 4, name);
	poke(d + 16, 2, VECTORS);
	poke(d + 18, 2, 34);  // the size of struct Library
	poke(d + 20, 2, 1);   // the version
	poke(d + 24, 4, name);
	const uint32_t n = m + BOOT_NODE;
	poke(n + 8, 1, 16);  // NT_BOOTNODE, and the priority 0: a floppy disk comes first
	poke(n + 10, 4, config_device);
	poke(config_device + 14, 1, peek(config_device + 14, 1) & ~2u);  // the board has its driver
	const uint32_t kind = (uint32_t)(uint8_t)g_kind[0] << 24 | (uint32_t)(uint8_t)g_kind[1] << 16 |
	                      (uint32_t)(uint8_t)g_kind[2] << 8 | (uint8_t)g_kind[3];
	const uint32_t packet[] = {
		g_base + DOS_NAME, name, 0, 0,  // names, unit, flags
		16, BLOCK / 4, 0, 1, 1, TRACK, RESERVED, 0, 0,  // the table's size, ..., heads, ..., blocks
		0, g_blocks / TRACK - 1, 30, 1, 0x7fffffff, 0x7ffffffe, 0, kind,  // cylinders, buffers, ...
	};
	_Static_assert(PACKET + sizeof(packet) <= MEMORY, "the memory from Kickstart");
	for (uint32_t i = 0; i < sizeof(packet) / 4; i++) poke(m + PACKET + i * 4, 4, packet[i]);
}

static bool transfer_blocks(uint32_t a, uint32_t block, uint32_t count, bool write_it) {
	uint16_t* m = memory(a, count * BLOCK);
	while (count) {
		const int w = window(block);
		if (w < 0) return false;
		uint32_t n = WINDOW / BLOCK - block % (WINDOW / BLOCK);
		if (n > count) n = count;
		uint8_t* const p = block_data(w, block);
		uint16_t* const disk = (uint16_t*)p;
		for (uint32_t i = 0; i < n * BLOCK / 2; i++) {
			if (write_it) disk[i] = __builtin_bswap16(m[i]);
			else m[i] = __builtin_bswap16(disk[i]);
		}
		if (write_it) changed(w, block, n);
		m += n * BLOCK / 2;
		block += n;
		count -= n;
	}
	return true;
}

// A struct IOStdReq. Returns whether the driver has to answer it.
static uint16_t io(uint32_t r) {
	enum { READ = 2, WRITE, UPDATE, CLEAR, FORMAT = 11, CHANGES = 13, NO_DISK, PROTECTED, ADD_CHANGE = 20, REMOVE_CHANGE };
	enum { QUICK = 1, E_COMMAND = -3, E_LENGTH = -4, E_ADDRESS = -5, E_DISK = 20, E_PROTECTED = 28 };
	const unsigned command = peek(r + 28, 2) & 0x7fff, flags = peek(r + 30, 1);
	const uint32_t length = peek(r + 36, 4), data = peek(r + 40, 4), offset = peek(r + 44, 4);
	uint32_t actual = 0;
	int error = 0;
	g_used = true;
	poke(r + 8, 1, 5);  // NT_MESSAGE
	switch (command) {
		case READ:
		case WRITE:
		case FORMAT:
			if (command != READ && g_frozen) {
				error = E_PROTECTED;
			} else if (length % BLOCK || offset % BLOCK || offset / BLOCK > g_blocks || length / BLOCK > g_blocks - offset / BLOCK) {
				error = E_LENGTH;
			} else if ((data & 1) || !memory(data, length)) {
				error = E_ADDRESS;
			} else {
				const uint32_t from = now_ms();
				const bool ok = (command == READ || new_stamp()) &&
				                transfer_blocks(data, offset / BLOCK, length / BLOCK, command != READ);
				const unsigned took = now_ms() - from;
				g_kb += length / 1024 + !(length / 1024);
				g_ms += took;
				if (took > g_longest) g_longest = took;
				if (ok) actual = length;
				else error = E_DISK;
			}
			break;
		case UPDATE: error = flush_all() ? 0 : E_DISK; break;
		case CLEAR:
		case 9:   // the motor
		case 10:  // seek
		case CHANGES:
		case NO_DISK:
		case REMOVE_CHANGE: break;
		case PROTECTED: actual = g_frozen ? 0xffffffff : 0; break;
		case ADD_CHANGE:  // to be answered when the disk is changed, which it never is
			poke(r + 30, 1, flags & ~(unsigned)QUICK);
			return 0;
		default: error = E_COMMAND; break;
	}
	poke(r + 31, 1, (uint8_t)error);
	poke(r + 32, 4, actual);
	return !(flags & QUICK);
}

// What Kickstart reads to find the board: in the upper four bits of every other word,
// and inverted but for the first byte
unsigned am_board_identity(const uint8_t id[16], unsigned a) {
	if (a == 0x40 || a == 0x42) return 0;  // no interrupt
	const unsigned b = a / 4 < 16 ? id[a / 4] : 0;
	const unsigned half = a & 2 ? b & 15 : b >> 4;
	return (a < 4 ? half : ~half & 15) << 12 | 0xfff;
}

static unsigned identity(unsigned a) {
	static const uint8_t ID[16] = {0xd1, 1, 0, 0, 0x07, 0xdb, 0, 0, 0, 1, 0, DIAG};  // 2011: for tests and hackers
	return am_board_identity(ID, a);
}

static unsigned read_word(unsigned a) {
	if (!g_base) return a >= 0xe80000 && a < 0xe80080 ? identity(a & 0x7e) : 0xffff;
	a -= g_base;
	if (a < DIAG) return identity(a & 0x7e);
	if (a < END) return ROM[(a - DIAG) / 2];
	// Only for the driver: a program that looks at the board must not write to the disk
	const uint32_t pc = (am_cpu_register(16) & 0xffffff) - g_base;
	if (pc < DIAG || pc >= END) return 0xffff;
	if (a == CALL_INSTALL) return install(am_cpu_register(12), am_cpu_register(11)), 0;
	if (a == CALL_IO) return io(am_cpu_register(9));
	return 0xffff;
}

unsigned am_hard_read(unsigned a, bool word) {
	if (g_fd < 0) return word ? 0xffff : 0xff;
	const unsigned v = read_word(a & ~1u);
	return word ? v : a & 1 ? v & 0xff : v >> 8;
}

void am_hard_write(unsigned a, bool word, unsigned v) {
	if (g_fd < 0 || g_base || a >= 0xe80080) return;
	const unsigned four = (word ? v >> 12 : v >> 4) & 15;
	if (a == 0xe8004a) g_base_low = four;
	if (a == 0xe80048) g_base = four << 20 | g_base_low << 16;
}

void am_hard_reset(void) {
	g_base = 0;
	g_base_low = 0;
	g_frozen = false;
}

// ---- States -------------------------------------------------------------------------

bool am_hard_state(am_hard_t* s) {
	memset(s, 0, sizeof(*s));
	if (g_fd < 0) return true;
	// Without a number, another disk that has none would be taken for this one
	if (!g_stamp && !g_frozen && !new_stamp()) return false;
	if (!flush_all()) return false;
	*s = (am_hard_t){1, g_base, g_stamp, g_frozen};
	g_stamped = false;
	return true;
}

bool am_hard_set_state(const am_hard_t* s) {
	if (g_fd < 0) return false;
	g_base = s->base & 0xff0000;
	g_frozen = s->frozen || !g_stampable || s->stamp != g_stamp;
	g_stamped = false;
	return g_frozen;
}
