#include "rom_cache.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#else
#include <sched.h>
#endif

static const char* TAG = "rom_cache";

#define SLOT_INVALID 0xFFFFu
#define PAGE_INVALID UINT32_MAX

static rom_cache_t s_cache;
bool g_rom_cache_active;
static uint32_t s_exec_page = PAGE_INVALID;
extern uint32_t g_rom_cache_fast_mask;
extern uint32_t g_rom_cache_check_mask;
#define s_active g_rom_cache_active

// Slot 0 is permanently pinned to ROM page 0 (cartridge header).
// Slot 1 is the "out-of-range padding" slot pre-filled with 0xFF, used when
// mGBA reads addresses inside the padded power-of-two view but past the
// real ROM size. Skip both when picking an LRU victim.
#define ROM_CACHE_PINNED_SLOTS 2u
// Reading ahead. Page p waits in slot p + 1, as long as that has no other use.
// Only the game's task changes the tables above; the other one just fills slots.
// It never holds the game up for longer than one part of a page.
enum { AHEAD_NONE, AHEAD_WANTED, AHEAD_READING, AHEAD_READY };
#define AHEAD_PART (16u * 1024u)
static _Atomic uint8_t s_ahead[ROM_CACHE_MAX_PAGES];
static _Atomic uint32_t s_ahead_next; // where the game was last: go on from there
static _Atomic uint32_t s_ahead_slot; // being filled, or 0
static _Atomic bool s_ahead_stop;
static int s_ahead_fd = -1;
#ifdef ESP_PLATFORM
static TaskHandle_t s_ahead_task;
static _Atomic bool s_ahead_done;
#endif

// Takes a page's state away from the reader. The state it had.
static uint32_t ahead_take(uint32_t page_idx) {
	return atomic_exchange(&s_ahead[page_idx], AHEAD_NONE);
}

// Lets the reader go on, while the game waits for it
static void ahead_wait(void) {
#ifdef ESP_PLATFORM
	vTaskDelay(1);
#else
	sched_yield();
#endif
}

static uint32_t evict_lru_slot(void) {
	uint32_t oldest_slot = ROM_CACHE_PINNED_SLOTS;
	uint32_t oldest_ts = UINT32_MAX;
	for (uint32_t i = ROM_CACHE_PINNED_SLOTS; i < s_cache.slot_count; ++i) {
		// mGBA fetches instructions through a direct pointer to the active
		// page's slot. Data reads can fault in other pages, but must not
		// replace bytes under that pointer before the next fetch remaps it.
		if (s_cache.slot_to_page[i] == s_exec_page) {
			continue;
		}
		// Of those that nobody has used yet the last one: games keep more of
		// what they need at the start
		if (s_cache.slot_last_used[i] < oldest_ts || (!oldest_ts && !s_cache.slot_last_used[i])) {
			oldest_ts = s_cache.slot_last_used[i];
			oldest_slot = i;
		}
	}
	return oldest_slot;
}

// Past the FILE's buffer: straight into PSRAM, in one transfer for each part of the
// file that is in one piece. Through the buffer a page took 49 ms.
static size_t read_at(int fd, long offset, uint8_t* dst, size_t bytes) {
	size_t got = 0;
	if (lseek(fd, offset, SEEK_SET) != offset) {
		return 0;
	}
	while (got < bytes) {
		ssize_t n = read(fd, dst + got, bytes - got);
		if (n <= 0) {
			break;
		}
		got += (size_t)n;
	}
	return got;
}

// A slot for the page, with its contents if they are there already (*ready)
static uint32_t find_slot(uint32_t page_idx, bool* ready) {
	uint32_t state = ahead_take(page_idx);
	*ready = state == AHEAD_READY;
	if (state != AHEAD_NONE) {
		// If the reader is at it, let it finish its part: should the card fail
		// one of the two, that must not end up over what the other has read
		while (state == AHEAD_READING && atomic_load(&s_ahead_slot) == page_idx + 1) {
			ahead_wait();
		}
		return page_idx + 1;
	}
	for (;;) {
		uint32_t slot = evict_lru_slot();
		if (s_cache.slot_to_page[slot] == SLOT_INVALID) {
			ahead_take(slot - 1); // what was read ahead goes first
		}
		if (atomic_load(&s_ahead_slot) != slot) {
			return slot;
		}
		ahead_wait(); // it sees that nobody wants the page any more
	}
}

static uint32_t load_page(uint32_t page_idx) {
	bool ready;
	uint32_t slot = find_slot(page_idx, &ready);
	uint16_t old_page = s_cache.slot_to_page[slot];
	if (old_page != SLOT_INVALID) {
		s_cache.page_to_slot[old_page] = SLOT_INVALID;
	}
	s_cache.page_to_slot[page_idx] = (uint16_t)slot;
	s_cache.slot_to_page[slot] = (uint16_t)page_idx;
	s_cache.slot_last_used[slot] = ++s_cache.lru_counter;
	atomic_store(&s_ahead_next, page_idx + 1);
	if (ready) {
		return slot;
	}

	FILE* fp = (FILE*)s_cache.fp;
	long offset = (long)page_idx * ROM_CACHE_PAGE_SIZE;
	long want = ROM_CACHE_PAGE_SIZE;
	if ((uint64_t)offset + want > s_cache.rom_size) {
		want = (long)(s_cache.rom_size - offset);
	}
	uint8_t* dst = (uint8_t*)s_cache.base + (size_t)slot * ROM_CACHE_PAGE_SIZE;
	size_t got = read_at(fileno(fp), offset, dst, (size_t)want);
	if ((long)got < want) {
		ESP_LOGE(TAG, "page %u: short read (%u of %ld)", (unsigned)page_idx, (unsigned)got, want);
		memset(dst + got, 0xFF, (size_t)((long)ROM_CACHE_PAGE_SIZE - (long)got));
	} else if (got < ROM_CACHE_PAGE_SIZE) {
		// Pad the rest of the slot for safety.
		memset(dst + got, 0xFF, ROM_CACHE_PAGE_SIZE - got);
	}
	s_cache.miss_count++;
	return slot;
}

bool rom_cache_read_ahead(void) {
	uint32_t page = atomic_load(&s_ahead_next);
	for (uint32_t i = 0;; ++i, ++page) {
		if (i >= s_cache.rom_pages) {
			return false;
		}
		if (page >= s_cache.rom_pages) {
			page = 0;
		}
		if (atomic_load(&s_ahead[page]) != AHEAD_WANTED) {
			continue;
		}
		atomic_store(&s_ahead_slot, page + 1); // before it is ours: see find_slot()
		uint8_t wanted = AHEAD_WANTED;
		if (atomic_compare_exchange_strong(&s_ahead[page], &wanted, AHEAD_READING)) {
			break;
		}
		atomic_store(&s_ahead_slot, 0);
	}
	uint8_t* dst = (uint8_t*)s_cache.base + (size_t)(page + 1) * ROM_CACHE_PAGE_SIZE;
	size_t offset = (size_t)page * ROM_CACHE_PAGE_SIZE;
	size_t want = s_cache.rom_size - offset;
	if (want > ROM_CACHE_PAGE_SIZE) {
		want = ROM_CACHE_PAGE_SIZE;
	}
	bool ok = true;
	for (size_t at = 0; at < want && ok; at += AHEAD_PART) {
		size_t part = want - at < AHEAD_PART ? want - at : AHEAD_PART;
		ok = atomic_load(&s_ahead[page]) == AHEAD_READING && !atomic_load(&s_ahead_stop) &&
		     read_at(s_ahead_fd, (long)(offset + at), dst + at, part) == part;
	}
	if (ok && want < ROM_CACHE_PAGE_SIZE) {
		memset(dst + want, 0xFF, ROM_CACHE_PAGE_SIZE - want);
	}
	// If the game has taken the page meanwhile, it has read it itself. If the
	// card gave nothing, the game tries again when it needs the page.
	uint8_t reading = AHEAD_READING;
	atomic_compare_exchange_strong(&s_ahead[page], &reading, ok ? AHEAD_READY : AHEAD_NONE);
	atomic_store(&s_ahead_slot, 0);
	return !atomic_load(&s_ahead_stop);
}

#ifdef ESP_PLATFORM
static void ahead_task(void* arg) {
	while (rom_cache_read_ahead()) {
	}
	atomic_store(&s_ahead_done, true);
	vTaskSuspend(NULL); // ahead_end() deletes it
}
#endif

static void ahead_begin(const char* path) {
	// A second file: its position is its own
	s_ahead_fd = open(path, O_RDONLY);
	if (s_ahead_fd < 0) {
		return;
	}
	atomic_store(&s_ahead_stop, false);
	atomic_store(&s_ahead_slot, 0);
	atomic_store(&s_ahead_next, 1);
	for (uint32_t page = 1; page < s_cache.rom_pages && page + 1 < s_cache.slot_count; ++page) {
		atomic_store(&s_ahead[page], AHEAD_WANTED);
	}
#ifdef ESP_PLATFORM
	// On the other core than the game, below everything else there. In PSRAM:
	// internal RAM is short.
	atomic_store(&s_ahead_done, false);
	if (xTaskCreatePinnedToCoreWithCaps(ahead_task, "gba_ahead", 4096, NULL, 1, &s_ahead_task, 0,
	                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
		s_ahead_task = NULL;
		ESP_LOGW(TAG, "no task to read ahead");
		for (uint32_t page = 0; page < ROM_CACHE_MAX_PAGES; ++page) {
			atomic_store(&s_ahead[page], AHEAD_NONE);
		}
	}
#endif
}

static void ahead_end(void) {
	atomic_store(&s_ahead_stop, true);
#ifdef ESP_PLATFORM
	if (s_ahead_task) {
		while (!atomic_load(&s_ahead_done)) {
			vTaskDelay(1);
		}
		vTaskDeleteWithCaps(s_ahead_task);
		s_ahead_task = NULL;
	}
#endif
	if (s_ahead_fd >= 0) {
		close(s_ahead_fd);
		s_ahead_fd = -1;
	}
	for (uint32_t page = 0; page < ROM_CACHE_MAX_PAGES; ++page) {
		atomic_store(&s_ahead[page], AHEAD_NONE);
	}
}

rom_cache_t* rom_cache_get(void) {
	return &s_cache;
}

uint32_t* rom_cache_exec_page(void) {
	return &s_exec_page;
}

const uint8_t* IRAM_ATTR rom_cache_page_for_addr(uint32_t rom_offset) {
	uint32_t page_idx = rom_offset >> ROM_CACHE_PAGE_SHIFT;
	if (page_idx >= s_cache.rom_pages) {
		// Out-of-range read in the padded power-of-two view. Return the
		// pre-filled 0xFF slot; this mirrors the behaviour real GBA carts
		// have for reads past the end of the ROM.
		return (const uint8_t*)s_cache.base + (size_t)1 * ROM_CACHE_PAGE_SIZE;
	}
	uint16_t slot = s_cache.page_to_slot[page_idx];
	if (slot == SLOT_INVALID) {
		slot = (uint16_t)load_page(page_idx);
	} else {
		s_cache.slot_last_used[slot] = ++s_cache.lru_counter;
		s_cache.hit_count++;
	}
	return (const uint8_t*)s_cache.base + (size_t)slot * ROM_CACHE_PAGE_SIZE;
}

void IRAM_ATTR rom_cache_set_exec_page(uint32_t rom_offset) {
	s_exec_page = rom_offset >> ROM_CACHE_PAGE_SHIFT;
}

uint32_t IRAM_ATTR rom_cache_load32(uint32_t rom_offset) {
	const uint8_t* page = rom_cache_page_for_addr(rom_offset);
	return *(const uint32_t*)(page + (rom_offset & ROM_CACHE_PAGE_MASK));
}

uint16_t IRAM_ATTR rom_cache_load16(uint32_t rom_offset) {
	const uint8_t* page = rom_cache_page_for_addr(rom_offset);
	return *(const uint16_t*)(page + (rom_offset & ROM_CACHE_PAGE_MASK));
}

uint8_t IRAM_ATTR rom_cache_load8(uint32_t rom_offset) {
	const uint8_t* page = rom_cache_page_for_addr(rom_offset);
	return page[rom_offset & ROM_CACHE_PAGE_MASK];
}

bool rom_cache_init(const char* path, size_t cache_bytes) {
	if (s_active) {
		rom_cache_deinit();
	}

	FILE* fp = fopen(path, "rb");
	if (!fp) {
		ESP_LOGE(TAG, "open %s failed", path);
		return false;
	}
	fseek(fp, 0, SEEK_END);
	long size = ftell(fp);
	if (size <= 0) {
		ESP_LOGE(TAG, "bad ROM size: %ld", size);
		fclose(fp);
		return false;
	}
	fseek(fp, 0, SEEK_SET);

	uint32_t rom_pages = (uint32_t)((size + ROM_CACHE_PAGE_SIZE - 1) >> ROM_CACHE_PAGE_SHIFT);
	if (rom_pages > ROM_CACHE_MAX_PAGES) {
		ESP_LOGE(TAG, "ROM too large: %u pages > %u", (unsigned)rom_pages, ROM_CACHE_MAX_PAGES);
		fclose(fp);
		return false;
	}

	// Round cache_bytes down to a page boundary.
	cache_bytes &= ~(size_t)ROM_CACHE_PAGE_MASK;
	if (cache_bytes < ROM_CACHE_PAGE_SIZE * 4) {
		ESP_LOGE(TAG, "cache too small: %u bytes", (unsigned)cache_bytes);
		fclose(fp);
		return false;
	}
	uint32_t slot_count = (uint32_t)(cache_bytes / ROM_CACHE_PAGE_SIZE);
	// We always reserve one slot for "out-of-range padding" (slot 1) and one
	// for pinned page 0, so we need at least PINNED_SLOTS + 1 working LRU
	// entries.
	if (slot_count < ROM_CACHE_PINNED_SLOTS + 1) {
		slot_count = ROM_CACHE_PINNED_SLOTS + 1;
		cache_bytes = (size_t)slot_count * ROM_CACHE_PAGE_SIZE;
	}
	// We need room for at most (rom_pages + 1 padding slot) total. Cap to
	// that so we don't allocate slots we'll never use.
	uint32_t max_useful = rom_pages + 1;
	if (slot_count > max_useful) {
		slot_count = max_useful;
		cache_bytes = (size_t)slot_count * ROM_CACHE_PAGE_SIZE;
	}

	ESP_LOGW(TAG, "alloc cache buffer: %u KiB in PSRAM", (unsigned)(cache_bytes / 1024));
	// On whole cache lines, for the SD card's DMA
	void* base = heap_caps_aligned_alloc(128, cache_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	if (!base) {
		ESP_LOGE(TAG, "cache buffer alloc failed: %u bytes", (unsigned)cache_bytes);
		fclose(fp);
		return false;
	}
	ESP_LOGW(TAG, "cache buffer at %p", base);
	// MALLOC_CAP_DMA: not the slow LP SRAM, PSRAM rather than that.
	const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
	const uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
	uint16_t* slot_to_page = heap_caps_malloc_prefer(slot_count * sizeof(uint16_t), 2, internal, external);
	uint32_t* slot_last_used = heap_caps_calloc_prefer(slot_count, sizeof(uint32_t), 2, internal, external);
	if (!slot_to_page || !slot_last_used) {
		ESP_LOGE(TAG, "metadata alloc failed: stp=%p slu=%p", (void*)slot_to_page, (void*)slot_last_used);
		free(slot_to_page);
		free(slot_last_used);
		heap_caps_free(base);
		fclose(fp);
		return false;
	}
	ESP_LOGW(TAG, "metadata: slot_to_page=%p slot_last_used=%p", (void*)slot_to_page, (void*)slot_last_used);
	for (uint32_t i = 0; i < slot_count; ++i) {
		slot_to_page[i] = SLOT_INVALID;
	}
	for (uint32_t i = 0; i < ROM_CACHE_MAX_PAGES; ++i) {
		s_cache.page_to_slot[i] = SLOT_INVALID;
	}
	// Padded view: round ROM size up to next power of two so mGBA never tries
	// to allocate a second toPow2 buffer at load time.
	size_t padded = (size_t)size;
	if (padded & (padded - 1)) {
		size_t p = 1;
		while (p < padded) {
			p <<= 1;
		}
		padded = p;
	}

	s_cache.base = base;
	s_cache.fp = fp;
	s_cache.rom_size = (size_t)size;
	s_cache.padded_size = padded;
	s_cache.rom_pages = rom_pages;
	s_cache.slot_count = slot_count;
	s_cache.slot_to_page = slot_to_page;
	s_cache.slot_last_used = slot_last_used;
	s_cache.lru_counter = 0;
	s_cache.hit_count = 0;
	s_cache.miss_count = 0;
	s_exec_page = PAGE_INVALID;
	s_active = true;
	g_rom_cache_fast_mask = 0xFFFFFFFFu;
	g_rom_cache_check_mask = 0xFFFFFFFFu;

	// Pin page 0 into slot 0 (cartridge header / vectors / mGBA init reads).
	long want0 = ROM_CACHE_PAGE_SIZE < (size_t)size ? ROM_CACHE_PAGE_SIZE : size;
	read_at(fileno(fp), 0, base, (size_t)want0);
	if ((size_t)want0 < ROM_CACHE_PAGE_SIZE) {
		memset((uint8_t*)base + want0, 0xFF, ROM_CACHE_PAGE_SIZE - want0);
	}
	s_cache.page_to_slot[0] = 0;
	s_cache.slot_to_page[0] = 0;
	s_cache.slot_last_used[0] = UINT32_MAX; // pinned

	// Slot 1: pre-filled 0xFF "out of range" padding page, returned for any
	// address in the padded power-of-two view past the real ROM end.
	memset((uint8_t*)base + ROM_CACHE_PAGE_SIZE, 0xFF, ROM_CACHE_PAGE_SIZE);
	s_cache.slot_to_page[1] = SLOT_INVALID;     // not mapped to a real page
	s_cache.slot_last_used[1] = UINT32_MAX;     // pinned

	ESP_LOGW(TAG, "ROM %ld bytes (padded %u), %u pages, %u-slot (%u KiB) cache; page 0 pinned, slot 1 padding", size,
	         (unsigned)padded, (unsigned)rom_pages, (unsigned)slot_count, (unsigned)(cache_bytes / 1024));
	ahead_begin(path);
	return true;
}

size_t rom_cache_padded_size(void) {
	return s_active ? s_cache.padded_size : 0;
}

const uint8_t* rom_cache_buffer_base(void) {
	return s_active ? (const uint8_t*)s_cache.base : NULL;
}

void rom_cache_deinit(void) {
	if (!s_active) {
		return;
	}
	ahead_end();
	if (s_cache.fp) {
		fclose((FILE*)s_cache.fp);
	}
	if (s_cache.base) {
		heap_caps_free(s_cache.base);
	}
	free(s_cache.slot_to_page);
	free(s_cache.slot_last_used);
	memset(&s_cache, 0, sizeof(s_cache));
	s_exec_page = PAGE_INVALID;
	s_active = false;
	g_rom_cache_fast_mask = 0;
	g_rom_cache_check_mask = 0;
}


size_t rom_cache_size(void) {
	return s_active ? s_cache.rom_size : 0;
}

void rom_cache_stats(uint64_t* hits, uint64_t* misses) {
	if (hits) {
		*hits = s_cache.hit_count;
	}
	if (misses) {
		*misses = s_cache.miss_count;
	}
}
