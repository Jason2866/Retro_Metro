// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "cpu_400mhz.h"

#if RM_CPU_400MHZ

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_ipc_isr.h"
#include "esp_private/rtc_clk.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/efuse_hal.h"
#include "soc/rtc.h"

namespace {

const unsigned MIN_REVISION = 100;         // v1.0, as major * 100 + minor
const int TEST_MS = 10000;                 // at 400 MHz
const int REFERENCE_MS = 1000;             // at 360 MHz
const size_t PSRAM_WORDS = 1024 * 1024 / 4;  // more than the L2 cache, for each core
const size_t RAM_WORDS = 8 * 1024 / 4;

// Survives a crash and a watchdog reset, but not switching the board off.
const uint32_t TRYING = 0x400C10C5;
RTC_NOINIT_ATTR uint32_t g_trying;

// The clock's source at 360 or 400 MHz. ESP-IDF refuses 400 MHz for these chips
// only as the CPU's frequency: told 360, it sets the dividers of the buses that
// 400 needs too (2 and 2), and takes the source as it is given.
void set_clock(int mhz) {
	rtc_cpu_freq_config_t c = {};
	c.source = SOC_CPU_CLK_SRC_CPLL;
	c.source_freq_mhz = (uint32_t)mhz;
	c.div.integer = 1;
	c.freq_mhz = 360;
	fflush(stdout);
	vTaskDelay(pdMS_TO_TICKS(20));  // the console sends its last bytes
	esp_ipc_isr_stall_other_cpu();
	rtc_clk_cpu_freq_set_config(&c);
	esp_rom_set_cpu_ticks_per_us((uint32_t)mhz);
	esp_ipc_isr_release_other_cpu();
}

// Against esp_timer, which runs from the crystal and not from the CPU's clock.
double measured_mhz() {
	int64_t t = esp_timer_get_time();
	uint32_t c = (uint32_t)esp_cpu_get_cycle_count();
	while (esp_timer_get_time() - t < 100000) {
	}
	c = (uint32_t)esp_cpu_get_cycle_count() - c;
	return (double)c / (double)(esp_timer_get_time() - t);
}

struct Result {
	uint32_t integer, real;            // checksums, the same in every pass
	uint32_t passes, errors;           // errors: wrong words in memory and wrong checksums
	int64_t compute_us, ram_us, psram_us;
};

struct Job {
	int ms;
	const Result* expected;  // null: these passes make the reference
	uint32_t *ram, *psram;
	SemaphoreHandle_t done;
	Result r;
};

uint32_t integers() {
	uint32_t h = 0x9E3779B9u, d = 1;
	for (uint32_t i = 1; i < 200000; i++) {
		h ^= h << 13, h ^= h >> 17, h ^= h << 5;
		d += h / (i | 1) + h % (i + 7);
		h += (uint32_t)(((uint64_t)h * d) >> 32);
	}
	return h ^ d;
}

uint32_t reals() {
	float x = 0.5f, sum = 0;
	for (int i = 1; i < 100000; i++) {
		x = 3.9f * x * (1.0f - x);
		sum += sqrtf(x) / (float)i;
	}
	uint32_t a, b;
	memcpy(&a, &x, 4), memcpy(&b, &sum, 4);
	return a ^ (b * 31);
}

uint32_t memory(uint32_t* p, size_t words, uint32_t seed) {
	uint32_t wrong = 0;
	for (size_t i = 0; i < words; i++) p[i] = (uint32_t)i * 2654435761u ^ seed;
	asm volatile("" ::: "memory");
	for (size_t i = 0; i < words; i++) wrong += p[i] != ((uint32_t)i * 2654435761u ^ seed);
	return wrong;
}

void worker(void* arg) {
	Job* j = (Job*)arg;
	Result& r = j->r;
	int64_t end = esp_timer_get_time() + (int64_t)j->ms * 1000;
	do {
		int64_t t0 = esp_timer_get_time();
		uint32_t a = integers(), b = reals();
		int64_t t1 = esp_timer_get_time();
		for (uint32_t i = 0; i < 16; i++) r.errors += memory(j->ram, RAM_WORDS, r.passes * 16 + i);
		int64_t t2 = esp_timer_get_time();
		r.errors += memory(j->psram, PSRAM_WORDS, ~r.passes);
		int64_t t3 = esp_timer_get_time();
		if (!r.passes) r.integer = a, r.real = b;
		const Result& want = j->expected ? *j->expected : r;
		r.errors += (a != want.integer) + (b != want.real);
		r.passes++;
		r.compute_us += t1 - t0, r.ram_us += t2 - t1, r.psram_us += t3 - t2;
		vTaskDelay(1);  // the idle task feeds the watchdog
	} while (esp_timer_get_time() < end);
	xSemaphoreGive(j->done);
	vTaskDelete(nullptr);
}

// Both cores at the same time. False if anything was wrong or memory is short.
bool run(int mhz, int ms, const Result* expected, Result* out) {
	Job jobs[2] = {};
	SemaphoreHandle_t done = xSemaphoreCreateCounting(2, 0);
	bool ok = done != nullptr;
	int started = 0;
	for (int core = 0; core < 2 && ok; core++) {
		Job& j = jobs[core];
		j.ms = ms, j.expected = expected, j.done = done;
		j.ram = (uint32_t*)heap_caps_malloc(RAM_WORDS * 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
		j.psram = (uint32_t*)heap_caps_malloc(PSRAM_WORDS * 4, MALLOC_CAP_SPIRAM);
		ok = j.ram && j.psram &&
		     xTaskCreatePinnedToCore(worker, "cpu_test", 4096, &j, 2, nullptr, core) == pdPASS;
		started += ok;
	}
	for (int i = 0; i < started; i++) xSemaphoreTake(done, portMAX_DELAY);
	if (!ok) printf("cpu: test not run, out of memory\n");
	for (int core = 0; core < started; core++) {
		const Result& r = jobs[core].r;
		printf("cpu: %d MHz core %d: %u passes, %u errors; a pass: compute %u us, RAM %u us, PSRAM %u us\n", mhz, core,
		       (unsigned)r.passes, (unsigned)r.errors, (unsigned)(r.compute_us / r.passes),
		       (unsigned)(r.ram_us / r.passes), (unsigned)(r.psram_us / r.passes));
		if (r.errors) ok = false;
	}
	if (ok && jobs[0].r.integer != jobs[1].r.integer) ok = false;
	if (ok && jobs[0].r.real != jobs[1].r.real) ok = false;
	if (out) *out = jobs[0].r;
	for (Job& j : jobs) heap_caps_free(j.ram), heap_caps_free(j.psram);
	if (done) vSemaphoreDelete(done);
	return ok;
}

}  // namespace

void rm_cpu_400mhz_begin(void) {
	const unsigned revision = efuse_hal_chip_revision();
	if (revision < MIN_REVISION) {
		printf("cpu: chip revision v%u.%u, 400 MHz needs v%u.%u, staying at %.1f MHz\n", revision / 100, revision % 100,
		       MIN_REVISION / 100, MIN_REVISION % 100, measured_mhz());
		return;
	}
	if (g_trying == TRYING) {
		g_trying = 0;
		printf("cpu: the test at 400 MHz crashed the last time, staying at %.1f MHz\n", measured_mhz());
		return;
	}
	Result reference;
	printf("cpu: chip revision v%u.%u, %.1f MHz measured, testing\n", revision / 100, revision % 100, measured_mhz());
	if (!run(360, REFERENCE_MS, nullptr, &reference)) {
		printf("cpu: no reference at 360 MHz, staying there\n");
		return;
	}
	g_trying = TRYING;
	set_clock(400);
	printf("cpu: %.1f MHz measured, testing %d s\n", measured_mhz(), TEST_MS / 1000);
	bool ok = run(400, TEST_MS, &reference, nullptr);
	if (!ok) set_clock(360);
	g_trying = 0;
	printf("cpu: test %s, going on at %.1f MHz\n", ok ? "passed" : "FAILED", measured_mhz());
}

#endif
