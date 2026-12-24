// The ROM cache with its reader as a real second thread, for this computer and
// not for the simulator. Arguments: scratch file, rounds, seed.
#include <pthread.h>

#include "esp_log.h"
#undef ESP_LOGW
#define ESP_LOGW(...) // hundreds of games are opened here
#include "rom_cache.c" // to stop the reader, as the firmware does with its task

#define PAGES 60u
#define BYTES (PAGES * ROM_CACHE_PAGE_SIZE - 30000u)

uint32_t g_rom_cache_fast_mask, g_rom_cache_check_mask;

static uint32_t word_at(uint32_t offset) {
	return (offset * 2654435761u) ^ (offset >> 7);
}

static void* reader(void* arg) {
	while (rom_cache_read_ahead()) {
	}
	return NULL;
}

static unsigned wrong_words(const uint8_t* page, uint32_t offset, uint32_t step) {
	unsigned wrong = 0;
	uint32_t start = offset & ~ROM_CACHE_PAGE_MASK;
	for (uint32_t o = 0; o < ROM_CACHE_PAGE_SIZE; o += step) {
		uint32_t expected = start + o < BYTES ? word_at(start + o) : 0xFFFFFFFFu;
		wrong += *(const uint32_t*)(page + o) != expected;
	}
	return wrong;
}

int main(int argc, char** argv) {
	if (argc < 4) return 2;
	FILE* f = fopen(argv[1], "wb");
	if (!f) return 2;
	for (uint32_t o = 0; o < BYTES; o += 4) {
		uint32_t w = word_at(o);
		fwrite(&w, 4, 1, f);
	}
	fclose(f);

	unsigned long wrong = 0, accesses = 0, misses = 0;
	srand((unsigned)atoi(argv[3]));
	for (int round = 0; round < atoi(argv[2]); round++) {
		static const uint32_t slots[3] = {PAGES + 1, 7, 40}; // all of the ROM, little, some
		if (!rom_cache_init(argv[1], slots[round % 3] * ROM_CACHE_PAGE_SIZE)) return 2;
		pthread_t thread;
		if (pthread_create(&thread, NULL, reader, NULL)) {
			puts("ROM cache: no second thread");
			rom_cache_deinit();
			return 2;
		}
		uint32_t exec = 0;
		const uint8_t* exec_page = rom_cache_page_for_addr(0);
		for (int i = 20 + rand() % 300; i; i--, accesses++) {
			uint32_t offset = (uint32_t)rand() % BYTES & ~3u;
			if (rand() % 4 == 0) { // the page that code runs from has to stay
				exec = offset;
				rom_cache_set_exec_page(offset);
				exec_page = rom_cache_page_for_addr(offset);
			} else {
				wrong += wrong_words(rom_cache_page_for_addr(offset), offset, 4 * (1 + (uint32_t)rand() % 600));
			}
			wrong += wrong_words(exec_page, exec, 4096);
			for (uint32_t p = 0; p < PAGES; p++) {
				uint16_t slot = s_cache.page_to_slot[p];
				wrong += slot != SLOT_INVALID && s_cache.slot_to_page[slot] != p;
			}
		}
		if (round & 1) atomic_store(&s_ahead_stop, true); // sometimes in the middle
		if (pthread_join(thread, NULL)) {
			puts("ROM cache: the second thread can't be joined");
			return 2; // it may still use the cache
		}
		misses += s_cache.miss_count;
		rom_cache_deinit();
	}
	remove(argv[1]);
	printf("ROM cache: %lu wrong, %lu accesses, %lu pages not read ahead in time\n", wrong, accesses, misses);
	return wrong != 0;
}
