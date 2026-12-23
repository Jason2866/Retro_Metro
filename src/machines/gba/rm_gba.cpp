// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Game Boy Advance in Retro_Metro: wraps mGBA (src/machines/gba/core/) with
// demand-paged ROM streaming from the SD card (rom_cache.c) for .gba files
// and rm_rom_load() fallback for .zip archives.

#include "machines/gba/rm_gba.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#ifdef MGBA_BENCH
#include <driver/gptimer.h>
#include <soc/cache_reg.h>
#include <soc/soc.h>
#endif
#endif

#include "machines/gba/gba_resample.h"
#include "rom/rm_rom_loader.h"
#include "settings/rm_settings.h"
#include "rom_cache.h"
#include "arm/arm_blockprof.h"
#include "arm/arm_jit.h"

extern "C" {
#include <mgba/core/core.h>
#include <mgba/core/interface.h>
#include <mgba/gba/core.h>
#include <mgba-util/audio-buffer.h>
#include <mgba-util/vfs.h>

// core.c: set GBAVideo.frameskipCounter for exactly the next emulated frame
// (1 = skip scanline drawing, 0 = draw). See gba_skip_video below.
extern "C" void GBACoreSkipFrameDraw(struct mCore* core, int skip);
extern "C" void GBACoreReserveMemory(void);  // the fast memory it needs, before anything else takes it
extern "C" void GBACoreReleaseMemory(void);
extern "C" const void* GBACoreLatestFrame(struct mCore* core);
}

#ifdef ESP_PLATFORM
extern "C" uint64_t g_gba_scanline_us;  // video-software.c: us spent drawing scanlines
extern "C" uint64_t g_gba_thread_busy_us, g_gba_thread_wait_us;  // thread-renderer.c
#endif

namespace {

const uint16_t GBA_W = 240;
const uint16_t GBA_H = 160;
const double GBA_FPS = 16777216.0 / 280896.0;  // ~59.7275 Hz
const size_t GBA_CACHE_BYTES = 8u * 1024u * 1024u;
const size_t GBA_CACHE_FALLBACK_BYTES = 4u * 1024u * 1024u;
// Kept free next to the page cache for what mGBA allocates after it (the
// core, EWRAM, audio and save buffers) plus per-frame state saves.
const size_t GBA_CACHE_RESERVE_BYTES = 2u * 1024u * 1024u;
const size_t GBA_MAX_ROM_BYTES = 32u * 1024u * 1024u;

struct mCore* s_core = nullptr;
uint16_t* s_fb = nullptr;
struct VFile* s_save_vf = nullptr;
rm_rom_t s_zip_rom{};
bool s_has_zip_rom = false;
bool s_has_bios = false;
char s_info[64] = "";

// Audio state (stereo mGBA output -> mono sample_rate)
uint32_t s_in_rate = 32768;
uint32_t s_out_rate = 32000;
GbaResampler s_resampler;
int16_t* s_audio_buf = nullptr;
uint32_t s_audio_len = 0;

struct mAVStream s_av{};
struct mRTCSource s_rtc{};

// Perf counters for the board's periodic log: per-runFrame cost and the ROM
// cache's hit/miss delta since the last read.
uint64_t s_perf_frames = 0;
uint64_t s_perf_us_total = 0;
uint64_t s_perf_render_us = 0;
uint32_t s_perf_us_max = 0;
uint64_t s_cache_hits_seen = 0;
uint64_t s_cache_misses_seen = 0;

#ifdef MGBA_BENCH
// Measurement build (env esp32_p4_ev_bench): see bench_run().
char s_bench_state[320] = "";
bool s_bench_done = false;

uint32_t fnv1a(uint32_t h, const void* data, size_t n) {
	for (const uint8_t* p = (const uint8_t*)data; n--; p++) h = (h ^ *p) * 16777619u;
	return h;
}

void bench_prepare(const char* rom_path) {
	const char* file = strrchr(rom_path, '/');
	file = file ? file + 1 : rom_path;
	const char* dot = strrchr(file, '.');
	snprintf(s_bench_state, sizeof(s_bench_state), "/sdcard/retro_metro/saves/gba/%.*s.state2",
	         (int)(dot ? dot - file : (ptrdiff_t)strlen(file)), file);
	s_bench_done = false;
}
#endif

void rtc_sample(struct mRTCSource*) {}
#ifdef MGBA_BENCH
time_t rtc_unix_time(struct mRTCSource*) {
	return 1700000000;
}  // the same in every run
#else
time_t rtc_unix_time(struct mRTCSource*) {
	return time(nullptr);
}
#endif

void audio_rate_changed(struct mAVStream*, unsigned rate) {
	if (rate > 0) s_in_rate = rate;
}

MGBA_HOT_HIGH void audio_post_buffer(struct mAVStream*, struct mAudioBuffer* buf) {
	if (!buf || !s_audio_buf) return;
	int16_t tmp[512 * 2];
	while (mAudioBufferAvailable(buf) > 0) {
		size_t n = mAudioBufferRead(buf, tmp, 512);
		if (n == 0) break;
		for (size_t i = 0; i < n; i++) {
			int16_t cur = (int16_t)(((int32_t)tmp[2 * i] + (int32_t)tmp[2 * i + 1]) >> 1);
			s_resampler.push(cur, s_in_rate, s_out_rate, [](int16_t v) {
				if (s_audio_len < RM_MACHINE_AUDIO_MAX) s_audio_buf[s_audio_len++] = v;
			});
		}
	}
}

bool ends_with_ci(const char* s, const char* suf) {
	size_t ls = strlen(s), lf = strlen(suf);
	return ls >= lf && strcasecmp(s + ls - lf, suf) == 0;
}

void cleanup_resources() {
	if (s_core) {
		s_core->deinit(s_core);
		s_core = nullptr;
	}
	s_save_vf = nullptr;  // owned and closed by core->deinit()
	GBACoreReleaseMemory();
	ARMJitDeinit();
	rom_cache_deinit();
	if (s_has_zip_rom) {
		rm_rom_free(&s_zip_rom);
		s_has_zip_rom = false;
	}
	if (s_fb) {
		free(s_fb);
		s_fb = nullptr;
	}
	if (s_audio_buf) {
		free(s_audio_buf);
		s_audio_buf = nullptr;
	}
	s_has_bios = false;
	s_audio_len = 0;
	s_perf_frames = 0;
	s_perf_us_total = 0;
	s_perf_render_us = 0;
	s_perf_us_max = 0;
}

bool gba_start_file(const char* path, uint32_t sample_rate, const char* save_path, char* err, size_t cap) {
	cleanup_resources();
	s_out_rate = sample_rate ? sample_rate : 32000;
	s_in_rate = 32768;
	s_resampler.reset();
#ifdef MGBA_BENCH
	bench_prepare(path);
#endif

#ifdef MGBA_BLOCK_PROFILE
	ARMBlockProfInit();  // before the ROM cache takes the free PSRAM
#endif
	GBACoreReserveMemory();
	ARMJitInit();  // this too; the game runs without it as well

#ifdef ESP_PLATFORM
	s_fb = (uint16_t*)heap_caps_aligned_calloc(128, 1, (size_t)GBA_W * GBA_H * 2, MALLOC_CAP_SPIRAM);
	s_audio_buf = (int16_t*)heap_caps_malloc(sizeof(int16_t) * RM_MACHINE_AUDIO_MAX, MALLOC_CAP_SPIRAM);
#else
	s_fb = (uint16_t*)calloc((size_t)GBA_W * GBA_H, 2);
	s_audio_buf = (int16_t*)malloc(sizeof(int16_t) * RM_MACHINE_AUDIO_MAX);
#endif
	if (!s_fb || !s_audio_buf) {
		snprintf(err, cap, "out of memory for GBA buffers");
		cleanup_resources();
		return false;
	}

	struct VFile* rom_vf = nullptr;
	bool streamed = false;
	if (ends_with_ci(path, ".zip")) {
		const rm_system_info_t* gba_system = rm_system_by_id("gba");
		if (!gba_system) {
			snprintf(err, cap, "GBA system definition unavailable");
			cleanup_resources();
			return false;
		}
		rm_rom_status_t status = rm_rom_load(path, gba_system, GBA_MAX_ROM_BYTES, &s_zip_rom);
		if (status != RM_ROM_OK) {
			snprintf(err, cap, "failed to load GBA archive: %s", rm_rom_status_str(status));
			cleanup_resources();
			return false;
		}
		s_has_zip_rom = true;
		rom_vf = VFileFromMemory(s_zip_rom.data, s_zip_rom.size);
	} else {
		// Demand-paged ROM streaming. The cache is sized to the PSRAM actually
		// free: every extra resident 64 KiB page avoids a synchronous SD read in
		// the middle of a frame. rom_cache_init caps the slot count at
		// rom_pages + 1, so asking for more than the ROM needs costs only what
		// the ROM can use; the fixed sizes are fallbacks for a fragmented heap
		// where the adaptive request doesn't fit.
		size_t sizes[3];
		size_t n = 0;
#ifdef ESP_PLATFORM
		size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
		if (largest > GBA_CACHE_RESERVE_BYTES) {
			sizes[n++] = largest - GBA_CACHE_RESERVE_BYTES;
		}
#endif
		sizes[n++] = GBA_CACHE_BYTES;
		sizes[n++] = GBA_CACHE_FALLBACK_BYTES;
		bool opened = false;
		for (size_t i = 0; i < n && !opened; ++i) opened = rom_cache_init(path, sizes[i]);
		if (!opened) {
			snprintf(err, cap, "failed to open GBA ROM for streaming: %s", path);
			cleanup_resources();
			return false;
		}
		streamed = true;
		rom_vf = VFileFromMemory((void*)rom_cache_buffer_base(), rom_cache_padded_size());
	}
	if (!rom_vf) {
		snprintf(err, cap, "VFileFromMemory failed");
		cleanup_resources();
		return false;
	}

	s_core = GBACoreCreate();
	if (!s_core) {
		rom_vf->close(rom_vf);
		snprintf(err, cap, "GBACoreCreate failed");
		cleanup_resources();
		return false;
	}
	mCoreConfigSetDefaultValue(&s_core->config, "idleOptimization", "detect");
	if (!s_core->init(s_core)) {
		rom_vf->close(rom_vf);
		snprintf(err, cap, "mGBA core init failed");
		cleanup_resources();
		return false;
	}

	s_core->opts.mute = false;
	s_core->opts.volume = 0x100;
	s_core->opts.frameskip = 0;
	s_core->reloadConfigOption(s_core, nullptr, nullptr);
	s_core->setVideoBuffer(s_core, s_fb, GBA_W);

	s_av = {};
	s_av.audioRateChanged = audio_rate_changed;
	s_av.postAudioBuffer = audio_post_buffer;
	s_core->setAudioBufferSize(s_core, 512);
	s_core->setAVStream(s_core, &s_av);
	if (s_core->audioSampleRate) {
		unsigned r = s_core->audioSampleRate(s_core);
		if (r > 0) s_in_rate = r;
	}

	// Optional real GBA BIOS on SD card, unless switched off in Game settings
	// ("Original GBA BIOS"); else the built-in HLE BIOS, which is faster.
	struct VFile* bios_vf = NULL;
	if (rm_settings_get("game.gba_bios")) {
		bios_vf = VFileOpen("/sdcard/gba_bios.bin", O_RDONLY);
		if (!bios_vf) bios_vf = VFileOpen("/sdcard/bios/gba_bios.bin", O_RDONLY);
	}
	if (bios_vf) {
		if (s_core->loadBIOS && s_core->loadBIOS(s_core, bios_vf, 0)) {
			s_has_bios = true;
		} else {
			bios_vf->close(bios_vf);
		}
	}

	if (!s_core->loadROM(s_core, rom_vf)) {
		rom_vf->close(rom_vf);
		snprintf(err, cap, "mGBA rejected ROM");
		cleanup_resources();
		return false;
	}

	if (save_path && *save_path) {
		s_save_vf = VFileOpen(save_path, O_RDWR | O_CREAT);
		if (s_save_vf && s_core->loadSave) {
			if (!s_core->loadSave(s_core, s_save_vf)) {
				s_save_vf->close(s_save_vf);
				s_save_vf = nullptr;
			}
		}
	}

	s_rtc = {};
	s_rtc.sample = rtc_sample;
	s_rtc.unixTime = rtc_unix_time;
	mCoreSetRTC(s_core, &s_rtc);

	s_core->reset(s_core);
	snprintf(s_info, sizeof(s_info), "mGBA (%s, %s)", streamed ? "SD-streamed" : "zip-RAM",
	         s_has_bios ? "real BIOS" : "HLE BIOS");
	return true;
}

void gba_stop(void) {
	cleanup_resources();
}

void gba_set_buttons(uint32_t b) {
	if (!s_core) return;
	uint32_t keys = 0;
	if (b & RM_BTN_A) keys |= 1u << 0;
	if (b & RM_BTN_B) keys |= 1u << 1;
	if (b & RM_BTN_SELECT) keys |= 1u << 2;
	if (b & RM_BTN_START) keys |= 1u << 3;
	if (b & RM_BTN_RIGHT) keys |= 1u << 4;
	if (b & RM_BTN_LEFT) keys |= 1u << 5;
	if (b & RM_BTN_UP) keys |= 1u << 6;
	if (b & RM_BTN_DOWN) keys |= 1u << 7;
	if (b & RM_BTN_R) keys |= 1u << 8;
	if (b & RM_BTN_L) keys |= 1u << 9;
	s_core->setKeys(s_core, keys);
}

#ifdef MGBA_BENCH
// Runs the same frames from save slot 2 a few times, without buttons, and
// prints what they cost and a checksum of the machine, picture and sound they
// end with: a change that only makes the core faster leaves those alone.
void bench_run(void);
#endif

void gba_run_frame(void) {
	if (!s_core) return;
#ifdef MGBA_BENCH
	if (!s_bench_done) {
		s_bench_done = true;
		bench_run();
	}
#endif
	s_audio_len = 0;
#ifdef ESP_PLATFORM
	int64_t t0 = esp_timer_get_time();
	uint64_t r0 = g_gba_scanline_us;
#endif
	s_core->runFrame(s_core);
#ifdef ESP_PLATFORM
	uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
	s_perf_render_us += g_gba_scanline_us - r0;
	s_perf_frames++;
	s_perf_us_total += us;
	if (us > s_perf_us_max) s_perf_us_max = us;
#endif
#ifdef MGBA_BLOCK_PROFILE
	ARMBlockProfFrame();
#endif
}

// The frame just emulated: waits until the other core has drawn it.
const uint16_t* gba_frame_exact(void) {
	if (s_core) {
		const void* pixels;
		size_t stride;
		s_core->getPixels(s_core, &pixels, &stride);
	}
	return s_fb;
}

// The newest finished frame. With the renderer on the other core that can be
// the one before the frame just emulated; it doesn't wait for it.
const uint16_t* gba_frame(void) {
	if (!s_core) return s_fb;
	if (const void* latest = GBACoreLatestFrame(s_core)) return (const uint16_t*)latest;
	return gba_frame_exact();
}

uint32_t gba_audio(int16_t* out, uint32_t cap) {
	if (!s_audio_buf) return 0;
	uint32_t n = s_audio_len < cap ? s_audio_len : cap;
	if (n && out) memcpy(out, s_audio_buf, n * sizeof(int16_t));
	return n;
}

bool gba_has_battery(void) {
	return s_save_vf != nullptr;
}

bool gba_save(void) {
	if (!s_save_vf || !s_core || !s_core->savedataClone) return false;
	void* save_data = nullptr;
	size_t save_size = s_core->savedataClone(s_core, &save_data);
	if (!save_data || !save_size) {
		free(save_data);
		return false;
	}
	bool ok = s_save_vf->sync(s_save_vf, save_data, save_size);
	free(save_data);
	return ok;
}

bool gba_state_save(const char* path) {
	if (!s_core || !path) return false;
	size_t sz = s_core->stateSize(s_core);
#ifdef ESP_PLATFORM
	void* buf = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	if (!buf) buf = malloc(sz);
#else
	void* buf = malloc(sz);
#endif
	if (!buf) return false;
	bool ok = s_core->saveState(s_core, buf);
	if (ok) {
		FILE* fp = fopen(path, "wb");
		ok = fp && fwrite(buf, 1, sz, fp) == sz;
		if (fp) fclose(fp);
	}
	free(buf);
	return ok;
}

// Why the last gba_state_load() failed, if known.
const char* s_state_error = nullptr;

// mGBA refuses a state made with the other BIOS (original or built-in) when
// the CPU was in the BIOS then, as it often is (waiting for the next frame).
const char* state_bios_error(const void* state) {
	uint32_t saved;
	memcpy(&saved, (const uint8_t*)state + 4, sizeof(saved));  // after the version (mgba/internal/gba/serialize.h)
	bool saved_original = saved == 0xBAAE187F;                   // GBA_BIOS_CHECKSUM, the official BIOS
	if (saved_original == s_has_bios) return nullptr;
	return saved_original ? "it was saved with the original BIOS. Switch on Game settings > Original GBA BIOS."
	                      : "it was saved with the built-in BIOS. Switch off Game settings > Original GBA BIOS.";
}

const char* gba_state_load_error(void) {
	return s_state_error;
}

bool gba_state_load(const char* path) {
	s_state_error = nullptr;
	if (!s_core || !path) return false;
	// Not through a FILE's small buffer: that took 0.3 s
	int fd = open(path, O_RDONLY);
	if (fd < 0) return false;
	size_t sz = s_core->stateSize(s_core);
#ifdef ESP_PLATFORM
	void* buf = heap_caps_aligned_alloc(128, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);  // whole cache lines, for DMA
	if (!buf) buf = malloc(sz);
#else
	void* buf = malloc(sz);
#endif
	bool ok = false;
	if (buf) {
		size_t got = 0;
		for (ssize_t n; got < sz && (n = read(fd, (uint8_t*)buf + got, sz - got)) > 0;) got += (size_t)n;
		ok = got == sz && s_core->loadState(s_core, buf);
		if (!ok) s_state_error = state_bios_error(buf);
		free(buf);
	}
	close(fd);
	return ok;
}

#ifdef MGBA_BENCH
// The caches' own counters for this core (the game runs on core 1), and the
// instructions it ran.
struct BenchCounters {
	uint32_t i_hit, i_miss, d_hit, d_miss, i2_hit, i2_miss, d2_hit, d2_miss, instructions;
};

void bench_counters_clear() {
	const uint32_t l1 = CACHE_L1_IBUS1_CNT_CLR | CACHE_L1_DBUS1_CNT_CLR;
	const uint32_t l2 = CACHE_L2_IBUS1_CNT_CLR | CACHE_L2_DBUS1_CNT_CLR;
	REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, l1);
	REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, l2);
	REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, CACHE_L1_IBUS1_CNT_ENA | CACHE_L1_DBUS1_CNT_ENA);
	REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, CACHE_L2_IBUS1_CNT_ENA | CACHE_L2_DBUS1_CNT_ENA);
}

BenchCounters bench_counters() {
	uint32_t n;
	asm volatile("csrr %0, minstret" : "=r"(n));
	return {REG_READ(CACHE_L1_IBUS1_ACS_HIT_CNT_REG),
	        REG_READ(CACHE_L1_IBUS1_ACS_MISS_CNT_REG),
	        REG_READ(CACHE_L1_DBUS1_ACS_HIT_CNT_REG),
	        REG_READ(CACHE_L1_DBUS1_ACS_MISS_CNT_REG),
	        REG_READ(CACHE_L2_IBUS1_ACS_HIT_CNT_REG),
	        REG_READ(CACHE_L2_IBUS1_ACS_MISS_CNT_REG),
	        REG_READ(CACHE_L2_DBUS1_ACS_HIT_CNT_REG),
	        REG_READ(CACHE_L2_DBUS1_ACS_MISS_CNT_REG),
	        n};
}

// A sampling profiler: a timer interrupt on this core notes where the game
// task was. "BH <address> <samples>" lines, one per 16 bytes of code; match
// them with the ELF's symbols.
const uint32_t BH_IRAM = 0x4ff00000, BH_IRAM_SIZE = 0x40000, BH_FLASH = 0x40000000, BH_FLASH_SIZE = 0x400000;
uint16_t* s_bh = nullptr;
TaskHandle_t s_bh_task;
gptimer_handle_t s_bh_timer;

bool IRAM_ATTR bh_tick(gptimer_handle_t, const gptimer_alarm_event_data_t*, void*) {
	TaskHandle_t t = xTaskGetCurrentTaskHandle();
	if (t != s_bh_task) return false;
	uint32_t pc = **(uint32_t**)t;  // the interrupted task's saved frame starts with its pc
	if (pc - BH_IRAM < BH_IRAM_SIZE) s_bh[(pc - BH_IRAM) >> 4]++;
	else if (pc - BH_FLASH < BH_FLASH_SIZE) s_bh[(BH_IRAM_SIZE + pc - BH_FLASH) >> 4]++;
	return false;
}

bool s_bh_running = false;

void bh_start() {
	size_t size = ((BH_IRAM_SIZE + BH_FLASH_SIZE) >> 4) * sizeof(uint16_t);
	if (!s_bh_timer) {
		if (!s_bh) s_bh = (uint16_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
		s_bh_task = xTaskGetCurrentTaskHandle();
		gptimer_config_t cfg = {};
		cfg.clk_src = GPTIMER_CLK_SRC_DEFAULT;
		cfg.direction = GPTIMER_COUNT_UP;
		cfg.resolution_hz = 1000000;
		gptimer_event_callbacks_t cb = {};
		cb.on_alarm = bh_tick;
		gptimer_alarm_config_t alarm = {};
		alarm.alarm_count = 97;
		alarm.flags.auto_reload_on_alarm = true;
		if (!s_bh || gptimer_new_timer(&cfg, &s_bh_timer) != ESP_OK) {
			s_bh_timer = nullptr;
			printf("bench: no sampling profiler (out of memory or timers)\n");
			return;
		}
		gptimer_register_event_callbacks(s_bh_timer, &cb, nullptr);
		gptimer_set_alarm_action(s_bh_timer, &alarm);
		gptimer_enable(s_bh_timer);
	}
	memset(s_bh, 0, size);  // only this round's samples
	s_bh_running = gptimer_start(s_bh_timer) == ESP_OK;
}

void bh_stop() {
	if (s_bh_running) gptimer_stop(s_bh_timer);
	s_bh_running = false;
}

void bh_report() {
	if (!s_bh_timer) return;
	bh_stop();
	for (uint32_t i = 0; i < (BH_IRAM_SIZE + BH_FLASH_SIZE) >> 4; i++) {
		if (s_bh[i] < 3) continue;
		uint32_t a = i << 4;
		printf("BH %08lx %u\n", (unsigned long)(a < BH_IRAM_SIZE ? BH_IRAM + a : BH_FLASH + a - BH_IRAM_SIZE), s_bh[i]);
	}
	printf("BH end\n");
}

void bench_run(void) {
	const unsigned FRAMES = 600;
	for (unsigned round = 0; round < 4; round++) {
		// In the slow scene about every third frame is shown; round 2 draws them
		// all, as at full speed.
		const unsigned DRAW_EVERY = round == 2 ? 1 : 3;
		if (round == 3) bh_start();  // the other rounds' times are without it
		if (!gba_state_load(s_bench_state)) {
			printf("bench: can't load %s\n", s_bench_state);
			bh_stop();
			return;
		}
		s_core->setKeys(s_core, 0);
		s_resampler.reset();
		mAudioBufferClear(s_core->getAudioBuffer(s_core));
		uint32_t sound = 2166136261u;
		uint64_t r0 = g_gba_scanline_us;
		int64_t busy = 0;
		uint32_t worst = 0;
		uint64_t c[9] = {};
		uint64_t wait0 = g_gba_thread_wait_us, busy0 = g_gba_thread_busy_us;
		for (unsigned f = 0; f < FRAMES; f++) {
			GBACoreSkipFrameDraw(s_core, f % DRAW_EVERY != DRAW_EVERY - 1);
			s_audio_len = 0;
			bench_counters_clear();
			BenchCounters b = bench_counters();
			int64_t t0 = esp_timer_get_time();
			s_core->runFrame(s_core);
			if (f % DRAW_EVERY == DRAW_EVERY - 1) gba_frame();  // as the game loop does before it presents
			uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
			BenchCounters e = bench_counters();
			for (int i = 0; i < 9; i++) c[i] += ((uint32_t*)&e)[i] - ((uint32_t*)&b)[i];
			busy += us;
			if (us > worst) worst = us;
			sound = fnv1a(sound, s_audio_buf, s_audio_len * sizeof(int16_t));
#ifdef MGBA_BLOCK_PROFILE
			ARMBlockProfFrame();
#endif
			if (f % 60 == 59) vTaskDelay(2);  // the idle task's watchdog
		}
		uint32_t machine = 0;
		size_t sz = s_core->stateSize(s_core);
		void* buf = heap_caps_calloc(1, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
		if (buf && s_core->saveState(s_core, buf)) machine = fnv1a(2166136261u, buf, sz);
		free(buf);
		printf(
			"bench: round %u, %u frames: %.2f ms/frame (worst %.2f), of it drawing %.2f; "
			"machine %08lx picture %08lx sound %08lx\n",
			round, FRAMES, busy / 1000.0 / FRAMES, worst / 1000.0, (g_gba_scanline_us - r0) / 1000.0 / FRAMES,
			(unsigned long)machine, (unsigned long)fnv1a(2166136261u, gba_frame_exact(), (size_t)GBA_W * GBA_H * 2),
			(unsigned long)sound);
#ifdef MGBA_JIT
		const struct ARMJitStats& j = g_arm_jit_stats;
		printf(
			"bench: translated since the start: %lu blocks, %lu KB; %lu again into internal RAM; dropped all %lu times, "
			"internal %lu; of the events in translated code %lu of %lu came in internal RAM\n",
			(unsigned long)j.slowBlocks, (unsigned long)(j.slowBytes >> 10), (unsigned long)j.fastBlocks,
			(unsigned long)j.flushes, (unsigned long)j.fastFlushes, (unsigned long)j.fastSamples,
			(unsigned long)j.samples);
#endif
		printf("bench: waiting for the other core %.2f ms/frame, it drew %.2f ms/frame\n",
		       (g_gba_thread_wait_us - wait0) / 1000.0 / FRAMES, (g_gba_thread_busy_us - busy0) / 1000.0 / FRAMES);
		printf(
			"bench: per frame, thousands: instructions %.0f; L1 code hit %.0f miss %.1f, data hit %.0f miss %.1f; "
			"L2 code hit %.1f miss %.2f, data hit %.1f miss %.2f\n",
			c[8] / 1e3 / FRAMES, c[0] / 1e3 / FRAMES, c[1] / 1e3 / FRAMES, c[2] / 1e3 / FRAMES, c[3] / 1e3 / FRAMES,
			c[4] / 1e3 / FRAMES, c[5] / 1e3 / FRAMES, c[6] / 1e3 / FRAMES, c[7] / 1e3 / FRAMES);
	}
	bh_report();
	// A reset takes the renderer down and up again (deinit, init).
	for (int i = 0; i < 2; i++) {
		s_core->reset(s_core);
		for (int f = 0; f < 30; f++) s_core->runFrame(s_core);
	}
	printf("bench: after 2 resets picture %08lx\n",
	       (unsigned long)fnv1a(2166136261u, gba_frame_exact(), (size_t)GBA_W * GBA_H * 2));
}
#endif

void gba_reset(void) {
	if (s_core) s_core->reset(s_core);
}

const char* gba_info(void) {
	return s_info;
}

void gba_skip_video(bool skip) {
	if (!s_core || !s_core->board) return;
	// opts.frameskip is a render-every-Nth-frame rate whose phase isn't aligned
	// to the tick: it still rasterized ~half of all frames — including catch-up
	// frames that are never presented — and could skip the frame that IS
	// presented. frameskipCounter is checked per scanline (<= 0 draws) and
	// decremented once per frame at vblank, so this skips/draws exactly the
	// frame about to run: only the last frame of each rm_game_tick batch, the
	// one that gets presented, is rendered.
	GBACoreSkipFrameDraw(s_core, skip ? 1 : 0);
}

const rm_machine_t GBA_M = {
	"Game Boy Advance",
	GBA_W,
	GBA_H,
	GBA_FPS,
	nullptr,  // start (in-memory ROM) unused; uses start_file for SD streaming
	gba_stop,
	gba_set_buttons,
	gba_run_frame,
	gba_frame,
	gba_audio,
	gba_has_battery,
	gba_save,
	gba_state_save,
	gba_state_load,
	gba_reset,
	gba_info,
	[](const char*) {},
	nullptr,         // video_format
	gba_start_file,  // start_file
	gba_skip_video,
	gba_state_load_error,
};

}  // namespace

void gba_perf_stats(uint64_t* frames, uint64_t* us_total, uint64_t* render_us_total, uint32_t* us_max,
                    uint64_t* cache_hits, uint64_t* cache_misses) {
	if (frames) *frames = s_perf_frames;
	if (us_total) *us_total = s_perf_us_total;
	if (render_us_total) *render_us_total = s_perf_render_us;
	if (us_max) *us_max = s_perf_us_max;
	uint64_t h = 0, m = 0;
	rom_cache_stats(&h, &m);
	if (cache_hits) *cache_hits = h >= s_cache_hits_seen ? h - s_cache_hits_seen : 0;
	if (cache_misses) *cache_misses = m >= s_cache_misses_seen ? m - s_cache_misses_seen : 0;
	s_cache_hits_seen = h;
	s_cache_misses_seen = m;
	s_perf_frames = 0;
	s_perf_us_total = 0;
	s_perf_render_us = 0;
	s_perf_us_max = 0;
}

const rm_machine_t* rm_gba_machine(void) {
	return &GBA_M;
}
