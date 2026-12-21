// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Is the PSRAM reliable at the clock the console runs it at? Three parts:
// which read timing the driver picked at this boot, how far that choice is from
// the settings that fail, and a load test that
// compares controller settings and never ends. README.md
// explains how to read the report.
//
// Byte lanes: the PSRAM moves 16 bits per clock edge, so bytes 0 and 2 of a
// word are strobed by DQS0, bytes 1 and 3 by DQS1, and the two bytes of each
// strobe by opposite edges. Errors are counted per lane for that reason.

#include <inttypes.h>
#include <stdio.h>

#include <atomic>

#include "driver/temperature_sensor.h"
#include "esp_async_memcpy.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_private/rtc_clk.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/mspi_ll.h"
#include "soc/spi_mem_s_struct.h"

static const uint32_t SLOT_S = 40;
static const size_t REGION = 8 << 20;  // per core; a power of two
static const size_t WORDS = REGION / 4;
static const size_t SCAN_BYTES = 512 << 10;
static const uint32_t SCAN_READS = 4;
static const size_t DMA_BYTES = 512 << 10;
static const size_t ALIGN = 128;  // L2 cache line

// ---- Read timing -----------------------------------------------------------------

struct Timing {
  uint8_t phase, dqs, data;
};

static Timing get_timing() {
  auto &g = MSPI_IOMUX.psram_pin_group;
  return {(uint8_t)g.dqs0.reg_psram_dqs_phase, (uint8_t)g.dqs0.reg_psram_dqs_delay_90,
          (uint8_t)g.pin_group0[0].reg_psram_pin_dlc};
}

static void set_timing(const Timing &t) {
  mspi_timing_ll_set_dqs_phase(MSPI_LL_DQS_ID_0, (mspi_ll_dqs_phase_t)t.phase);
  mspi_timing_ll_set_dqs_phase(MSPI_LL_DQS_ID_1, (mspi_ll_dqs_phase_t)t.phase);
  for (int i = 0; i < MSPI_LL_PIN_MAX; i++) {
    bool dqs = i == MSPI_LL_PIN_DQS0 || i == MSPI_LL_PIN_DQS1;
    mspi_timing_ll_set_delayline((mspi_ll_pin_t)i, dqs ? t.dqs : t.data);
  }
  esp_rom_delay_us(20);
}

// The driver's own scale: steps 0..30, the middle has no delay at all.
static const int STEPS = 31;
static int step_of(const Timing &t) { return t.data ? 15 - t.data : 15 + t.dqs; }
static Timing at_step(uint8_t phase, int step) {
  return {phase, (uint8_t)(step > 15 ? step - 15 : 0), (uint8_t)(step < 15 ? 15 - step : 0)};
}

// The MPLL the driver sets; the PSRAM clock is half of it.
#if CONFIG_SPIRAM_SPEED == 250
#define MPLL_DRIVER 500
#elif CONFIG_SPIRAM_SPEED == 80
#define MPLL_DRIVER 320
#else
#define MPLL_DRIVER 400
#endif

static void mpll(uint32_t mhz) {
  rtc_clk_mpll_configure(CONFIG_XTAL_FREQ, mhz, false);
  esp_rom_delay_us(1000);
}

// ---- Data and errors ----------------------------------------------------------------

static inline uint32_t hash(uint32_t i, uint32_t seed) {
  uint32_t x = i * 0x9E3779B1u ^ seed;
  x ^= x >> 15;
  x *= 0x85EBCA77u;
  return x ^ x >> 13;
}

static std::atomic<uint32_t> g_lane[4], g_shown;
static std::atomic<uint64_t> g_bytes;
static std::atomic<bool> g_run, g_read_only;
static std::atomic<int> g_active;

// Writes back what is dirty and drops the lines, so the next read is a real one.
static void flush(void *p, size_t n) {
  ESP_ERROR_CHECK(esp_cache_msync(p, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE));
}

// One slip spoils a cache line; `g_read_slips` and `g_stored` count lines.
static std::atomic<uint32_t> g_read_slips, g_stored;
static std::atomic<uintptr_t> g_last_stored;

static void show(const char *what, const uint32_t *p, uint32_t want, uint32_t got) {
  for (int b = 0; b < 4; b++)
    if ((want ^ got) >> (8 * b) & 0xFF) g_lane[b]++;
  if (g_shown++ < 30) printf("ERROR %s %p want %08" PRIx32 " got %08" PRIx32 "\n", what, p, want, got);
}

// Drop the line and fetch it again. Good now means the memory was right all
// along. In the load loop the line may still hold stores of this pass: they are
// written back first, so none is lost (a slip in such a line counts as stored).
static uint32_t __attribute__((noinline)) recheck(uint32_t *p, uint32_t want, uint32_t got) {
  flush((void *)((uintptr_t)p & ~(ALIGN - 1)), ALIGN);
  bool misread = *(volatile uint32_t *)p == want;
  if (misread) g_read_slips++;
  else if (g_last_stored.exchange((uintptr_t)p & ~(ALIGN - 1)) != ((uintptr_t)p & ~(ALIGN - 1))) g_stored++;
  show(misread ? "misread" : "stored wrong", p, want, got);
  return want;
}

static void verify(uint32_t *p, size_t words, uint32_t seed, uint32_t seed2) {
  uintptr_t last = 0;
  for (size_t i = 0; i < words; i++) {
    uint32_t got = p[i], want = hash(i, seed) ^ (seed2 ? hash(i, seed2) : 0);
    if (__builtin_expect(got != want, 0)) {
      uintptr_t line = (uintptr_t)&p[i] & ~(ALIGN - 1);
      if (line != last) recheck(&p[i], want, got);
      last = line;
    }
  }
  g_bytes += words * 4;
}

// ---- Load ---------------------------------------------------------------------------

static uint32_t *g_region[2];
static uint32_t *g_dma[2];       // PSRAM
static uint32_t *g_dma_internal;  // target while nothing may write to PSRAM
static const size_t DMA_INTERNAL_BYTES = 16384;

static void cpu_load(void *arg) {
  int core = (int)(intptr_t)arg;
  uint32_t *p = g_region[core];
  uint32_t seed = 0x1234567u * (core + 1);
  for (uint32_t pass = 0; g_run; pass++) {
    if (g_read_only) {
      uint32_t sum = 0;
      for (size_t i = SCAN_BYTES / 4; i < WORDS && g_run; i += 8) sum += p[i];
      __asm__ volatile("" ::"r"(sum));
      continue;
    }
    seed = hash(pass, seed);
    for (size_t i = 0; i < WORDS; i++) p[i] = hash(i, seed);
    flush(p, REGION);
    // Every word once, in an order that misses the cache nearly every time: a
    // line is written back and another fetched, as in a game.
    uint32_t j = seed;
    for (size_t n = 0; n < WORDS; n++) {
      j = j * 1664525u + 1013904223u;
      uint32_t i = j & (WORDS - 1), got = p[i], want = hash(i, seed);
      if (__builtin_expect(got != want, 0)) got = recheck(&p[i], want, got);
      p[i] = got ^ hash(i, ~seed);
    }
    flush(p, REGION);
    verify(p, WORDS, seed, ~seed);
  }
  g_active--;
  vTaskDelete(nullptr);
}

static bool IRAM_ATTR dma_done(async_memcpy_handle_t, async_memcpy_event_t *, void *arg) {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR((SemaphoreHandle_t)arg, &woken);
  return woken;
}

static void dma_load(void *) {
  static SemaphoreHandle_t done = xSemaphoreCreateBinary();
  static async_memcpy_handle_t mcp;
  if (!mcp) {
    async_memcpy_config_t cfg = ASYNC_MEMCPY_DEFAULT_CONFIG();
    cfg.dma_burst_size = 64;
    ESP_ERROR_CHECK(esp_async_memcpy_install_gdma_axi(&cfg, &mcp));
  }
  for (uint32_t seed = 1; g_run; seed++) {
    if (g_read_only) {
      ESP_ERROR_CHECK(esp_async_memcpy(mcp, g_dma_internal, g_dma[0], DMA_INTERNAL_BYTES, dma_done, done));
      xSemaphoreTake(done, portMAX_DELAY);
      continue;
    }
    for (size_t i = 0; i < DMA_BYTES / 4; i++) g_dma[0][i] = hash(i, seed);
    flush(g_dma[0], DMA_BYTES);
    for (int n = 0; n < 16 && (g_run || !n); n++) {
      ESP_ERROR_CHECK(esp_async_memcpy(mcp, g_dma[~n & 1], g_dma[n & 1], DMA_BYTES, dma_done, done));
      xSemaphoreTake(done, portMAX_DELAY);
      g_bytes += DMA_BYTES;
    }
    flush(g_dma[0], DMA_BYTES);
    flush(g_dma[1], DMA_BYTES);
    verify(g_dma[0], DMA_BYTES / 4, seed, 0);
    verify(g_dma[1], DMA_BYTES / 4, seed, 0);
  }
  g_active--;
  vTaskDelete(nullptr);
}

static void start_load(bool read_only) {
  g_read_only = read_only;
  g_run = true;
  // While scanning, core 0 belongs to the scan.
  g_active = read_only ? 2 : 3;
  if (!read_only) xTaskCreatePinnedToCore(cpu_load, "load0", 4096, (void *)0, 1, nullptr, 0);
  xTaskCreatePinnedToCore(cpu_load, "load1", 4096, (void *)1, 1, nullptr, 1);
  xTaskCreatePinnedToCore(dma_load, "dma", 4096, nullptr, 2, nullptr, 1);
}

static void stop_load() {
  g_run = false;
  while (g_active) vTaskDelay(10);
}

// ---- Margin scan ---------------------------------------------------------------------
// Nothing is written to PSRAM here, and no dirty line of it is left in the
// cache: with a wrong timing only reads can go wrong.

static void scan_phase(uint32_t *p, uint8_t phase, const Timing &boot, uint32_t seed) {
  uint32_t err[STEPS][4] = {};
  for (int s = 0; s < STEPS; s++) {
    set_timing(at_step(phase, s));
    for (uint32_t r = 0; r < SCAN_READS; r++) {
      flush(p, SCAN_BYTES);
      for (size_t i = 0; i < SCAN_BYTES / 4; i++) {
        uint32_t x = p[i] ^ hash(i, seed);
        if (__builtin_expect(x != 0, 0))
          for (int b = 0; b < 4; b++)
            if (x >> (8 * b) & 0xFF) err[s][b]++;
      }
    }
    set_timing(boot);
    flush(p, SCAN_BYTES);
  }
  bool here = phase == boot.phase;
  for (int b = 0; b < 4; b++) {
    printf("  phase %d byte %d  ", phase, b);
    for (int s = 0; s < STEPS; s++) {
      bool chosen = here && s == step_of(boot);
      putchar(err[s][b] ? (chosen ? '!' : 'x') : (chosen ? 'O' : '.'));
    }
    if (here) {
      int c = step_of(boot), lo = c, hi = c;
      while (lo >= 0 && !err[lo][b]) lo--;
      while (hi < STEPS && !err[hi][b]) hi++;
      printf("  good steps below %d%s, above %d%s", c - lo - 1, lo < 0 ? "+" : "", hi - c - 1, hi == STEPS ? "+" : "");
    }
    printf("\n");
  }
}

static float celsius(temperature_sensor_handle_t t) {
  float c = 0;
  temperature_sensor_get_celsius(t, &c);
  return c;
}

static void scan(const char *what, const Timing &boot, temperature_sensor_handle_t temp, bool loaded) {
  const uint32_t seed = 0x5a5aa5a5;
  uint32_t *p = g_region[0];
  for (size_t i = 0; i < SCAN_BYTES / 4; i++) p[i] = hash(i, seed);
  flush(g_region[0], REGION);
  flush(g_region[1], REGION);
  flush(g_dma[0], DMA_BYTES);
  flush(g_dma[1], DMA_BYTES);
  printf("\n-- margin, %s, %.0f C ('.' good, 'x' errors, 'O' in use)\n", what, celsius(temp));
  if (loaded) start_load(true);
  for (uint8_t phase = 0; phase < MSPI_LL_DQS_PHASE_MAX; phase++) scan_phase(p, phase, boot, seed);
  if (loaded) stop_load();
}

// ---- Remedies ------------------------------------------------------------------------

struct Variant {
  const char *name;
  void (*apply)();
  uint32_t seconds, read_slips, stored, lane[4], fifo;
  uint64_t bytes;
};

static void dqs_hysteresis(int on) {
  auto &g = MSPI_IOMUX.psram_pin_group;
  g.dqs0.reg_psram_dqs_hys = g.dqs1.reg_psram_dqs_hys = on;
}

// Hysteresis on the strobe inputs makes the fault far more frequent, so those
// lines separate good settings from lucky ones.
static Variant g_variants[] = {
    {"hysteresis", [] { dqs_hysteresis(1); }},
#if CONFIG_SPIRAM_SPEED == 200
    {"hysteresis, 160 MHz", [] { dqs_hysteresis(1); mpll(320); }},
#elif CONFIG_SPIRAM_SPEED == 250
    {"hysteresis, 200 MHz", [] { dqs_hysteresis(1); mpll(400); }},
#endif
    {"as the driver sets it", [] {}},
    {"no read splice", [] { SPIMEM2.mem_ctrl1.mem_ar_splice_en = 0; }},
    {"phase 2 step 11", [] { set_timing(at_step(2, 11)); }},
#if CONFIG_SPIRAM_SPEED == 200
    {"160 MHz", [] { mpll(320); }},
#elif CONFIG_SPIRAM_SPEED == 250
    {"200 MHz", [] { mpll(400); }},
#endif
    {"hysteresis, phase 2 step 11", [] { dqs_hysteresis(1); set_timing(at_step(2, 11)); }},
};

static void try_variant(Variant &v, const Timing &boot) {
  const uint32_t ctrl1 = SPIMEM2.mem_ctrl1.val;
  const int hys = MSPI_IOMUX.psram_pin_group.dqs0.reg_psram_dqs_hys;
  const uint32_t fifo_bits = 3u << 28;  // DQS0/1 FIFO overflow

  g_read_slips = g_stored = 0;
  for (auto &l : g_lane) l = 0;
  g_bytes = 0;
  v.apply();
  SPIMEM2.mem_int_clr.val = fifo_bits;
  start_load(false);
  vTaskDelay(pdMS_TO_TICKS(SLOT_S * 1000));
  stop_load();
  v.fifo += (SPIMEM2.mem_int_raw.val & fifo_bits) != 0;
  SPIMEM2.mem_ctrl1.val = ctrl1;
  dqs_hysteresis(hys);
  set_timing(boot);
  mpll(MPLL_DRIVER);
  v.seconds += SLOT_S;
  v.read_slips += g_read_slips;
  v.stored += g_stored;
  v.bytes += g_bytes;
  for (int b = 0; b < 4; b++) v.lane[b] += g_lane[b];
}

extern "C" void app_main(void) {
  const Timing boot = get_timing();
  printf("PSRAM stress test, %d MHz, timing in use: phase %d step %d\n", CONFIG_SPIRAM_SPEED, boot.phase, step_of(boot));

  for (auto &r : g_region) r = (uint32_t *)heap_caps_aligned_alloc(ALIGN, REGION, MALLOC_CAP_SPIRAM);
  for (auto &r : g_dma) r = (uint32_t *)heap_caps_aligned_alloc(ALIGN, DMA_BYTES, MALLOC_CAP_SPIRAM);
  g_dma_internal =
      (uint32_t *)heap_caps_aligned_alloc(ALIGN, DMA_INTERNAL_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  if (!g_region[0] || !g_region[1] || !g_dma[0] || !g_dma[1] || !g_dma_internal) {
    printf("out of memory\n");
    return;
  }
  heap_caps_check_integrity_all(true);

  temperature_sensor_handle_t temp;
  temperature_sensor_config_t tc = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
  ESP_ERROR_CHECK(temperature_sensor_install(&tc, &temp));
  ESP_ERROR_CHECK(temperature_sensor_enable(temp));

  scan("idle", boot, temp, false);
  scan("under load", boot, temp, true);
#if CONFIG_SPIRAM_SPEED == 200
  mpll(320);
  scan("160 MHz, under load", boot, temp, true);
  mpll(MPLL_DRIVER);
#elif CONFIG_SPIRAM_SPEED == 250
  mpll(400);
  scan("200 MHz, under load", boot, temp, true);
  mpll(MPLL_DRIVER);
#endif
  for (uint32_t round = 1;; round++) {
    for (Variant &v : g_variants) {
      printf("try %s\n", v.name);
      try_variant(v, boot);
    }
    printf("\n-- round %" PRIu32 ", %.0f C. Bad cache lines while running:\n", round, celsius(temp));
    printf("%-28s %6s %8s %7s %7s  %-15s %s\n", "setting", "s", "MB seq.", "misread", "stored", "words, byte 0..3",
           "FIFO overflow");
    for (const Variant &v : g_variants)
      printf("%-28s %6" PRIu32 " %8" PRIu32 " %7" PRIu32 " %7" PRIu32 "  %3" PRIu32 " %3" PRIu32 " %3" PRIu32
             " %3" PRIu32 "  %" PRIu32 "\n",
             v.name, v.seconds, (uint32_t)(v.bytes >> 20), v.read_slips, v.stored, v.lane[0], v.lane[1], v.lane[2],
             v.lane[3], v.fifo);
    if (!heap_caps_check_integrity_all(true)) printf("heap damaged\n");
  }
}
